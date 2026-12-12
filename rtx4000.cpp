#include "rtx4000.hpp"

#include <format>
#include <utility>

namespace rtx4000 {

std::int32_t signed_literal(std::uint32_t value, int bits) {
    value &= (1u << bits) - 1u;
    return (value & (1u << (bits - 1)))
               ? static_cast<std::int32_t>(value) - (1 << bits)
               : static_cast<std::int32_t>(value);
}

std::uint32_t RTX4000::load_word(std::uint32_t address) const {
    address &= MASK & ~3u;  // BINAR word operations ignore low address bits
    auto it = memory.find(address);
    if (it == memory.end()) {
        throw Fault(std::format("unmapped word address {:#x}", address));
    }
    return it->second & MASK;
}

void RTX4000::store_word(std::uint32_t address, std::uint32_t value) {
    memory[address & MASK & ~3u] = value & MASK;
}

void RTX4000::push(std::uint32_t value) {
    if (data.size() >= stack_limit) {
        throw Fault("data stack overflow (paging/interrupt not modeled)");
    }
    data.push_back(value & MASK);
    dhi[0] = data.back();
}

std::uint32_t RTX4000::pop() {
    if (data.empty()) {
        throw Fault("data stack underflow");
    }
    std::uint32_t value = data.back();
    data.pop_back();
    dhi[0] = data.empty() ? 0u : data.back();
    return value;
}

void RTX4000::push_return(std::uint32_t value) {
    if (returns.size() >= stack_limit) {
        throw Fault("return stack overflow (paging/interrupt not modeled)");
    }
    returns.push_back(value & MASK);
}

void RTX4000::bind(std::uint32_t opcode, std::vector<Operation> steps, bool writable) {
    if (opcode >= 512 || steps.empty() || steps.size() > 512) {
        throw std::invalid_argument("opcode must be 9-bit; microprogram must have 1..512 steps");
    }
    auto opcode16 = static_cast<std::uint16_t>(opcode);
    if (writable && rom.count(opcode16)) {
        throw Fault("cannot overwrite ROM");
    }
    (writable ? ram : rom)[opcode16] = std::move(steps);
}

const std::vector<Operation>& RTX4000::steps(std::uint32_t opcode) const {
    auto opcode16 = static_cast<std::uint16_t>(opcode);
    if (auto it = ram.find(opcode16); it != ram.end()) {
        return it->second;
    }
    if (auto it = rom.find(opcode16); it != rom.end()) {
        return it->second;
    }
    throw Fault(std::format("unbound opcode {} (no historical ROM image supplied)", opcode));
}

void RTX4000::decode(std::uint32_t word) {
    std::uint32_t control = word & 3u;
    std::uint32_t field = (word >> 2) & 0x1FFFFFu;
    pending_flow = std::make_pair(control, field);
    if (control == 2) {  // TWO-OPS: A then B, each with signed six-bit literal
        decoded = {
            {(word >> 23) & 511u, signed_literal(word >> 17, 6)},
            {(word >> 8) & 511u, signed_literal(word >> 2, 6)},
        };
    } else {
        // CALL has an address; EXIT/JNEXT have a signed 21-bit literal.
        decoded = {{(word >> 23) & 511u,
                    control == 0 ? static_cast<std::int32_t>(field)
                                 : signed_literal(field, 21)}};
    }
    op_index = micro_index = 0;
    bus_left = 0;
    for (const auto& [opcode, literal] : decoded) {
        (void)literal;
        steps(opcode);  // fail closed on unbound opcodes before execution
    }
}

void RTX4000::flow() {
    auto [control, field] = *pending_flow;
    std::uint32_t sequential = (fetch_addr + 4) & MASK;
    if (control == 0) {  // CALL
        push_return(sequential);
        nar = ((page & 511u) << 23) | (field << 2);
    } else if (control == 1) {  // EXIT
        if (returns.empty()) {
            throw Fault("return stack underflow");
        }
        nar = returns.back();
        returns.pop_back();
    } else {  // TWO-OPS / JNEXT
        nar = sequential;
    }
    ++retired;
    word.reset();
    decoded.clear();
    pending_flow.reset();
    if (halt_requested) {
        halted = true;
    }
}

void RTX4000::tick() {
    // Advance one clock: execute at most one micro-op; minimum 2 clocks/opcode.
    if (halted) {
        throw Fault("halted");
    }
    ++cycles;
    if (!word) {
        fetch_addr = nar;
        word = load_word(nar);
        decode(*word);
        elapsed = 0;
    }
    ++elapsed;
    std::string event;
    if (bus_left) {
        --bus_left;
        event = "data-complete";
        if (!bus_left) {
            auto [micro, field] = std::move(*pending_bus);
            pending_bus.reset();
            micro.action(*this, field);
            advance_step();
        }
    } else if (op_index < decoded.size()) {
        auto [opcode, field] = decoded[op_index];
        Operation micro = steps(opcode)[micro_index];  // copy: action may rebind
        event = micro.name;
        if (micro.bus) {
            pending_bus = std::make_pair(std::move(micro), field);
            bus_left = 1;
        } else {
            micro.action(*this, field);
            advance_step();
        }
    } else {
        event = "idle";
    }
    trace.emplace_back(cycles, event, fetch_addr);
    if (elapsed >= 2 && op_index == decoded.size() && !bus_left) {
        flow();
    }
}

void RTX4000::advance_step() {
    auto opcode = decoded[op_index].first;
    ++micro_index;
    if (micro_index == steps(opcode).size()) {
        micro_index = 0;
        ++op_index;
    }
}

void RTX4000::run(std::uint64_t max_cycles) {
    for (std::uint64_t i = 0; i < max_cycles; ++i) {
        if (halted) {
            return;
        }
        tick();
    }
    if (!halted) {
        throw Fault(std::format("cycle budget exhausted at clock {}", cycles));
    }
}

std::uint32_t encode(std::uint32_t opcode, std::int32_t operand, std::uint32_t control) {
    if (opcode >= 512 || (control != 0 && control != 1 && control != 3)) {
        throw std::invalid_argument("invalid opcode/control");
    }
    std::uint32_t field;
    if (control == 0) {
        if ((operand & 3) != 0 || operand < 0 || operand >= static_cast<std::int32_t>(1u << 23)) {
            throw std::invalid_argument("CALL target must be aligned and within an 8 MiB page");
        }
        field = static_cast<std::uint32_t>(operand) >> 2;
    } else {
        if (operand < -(1 << 20) || operand >= (1 << 20)) {
            throw std::invalid_argument("literal must fit signed 21 bits");
        }
        field = static_cast<std::uint32_t>(operand) & 0x1FFFFFu;
    }
    return (opcode << 23) | (field << 2) | control;
}

std::uint32_t encode_dual(std::uint32_t a, std::int32_t lit_a, std::uint32_t b, std::int32_t lit_b) {
    if (a >= 512 || b >= 512 || lit_a < -32 || lit_a > 31 || lit_b < -32 || lit_b > 31) {
        throw std::invalid_argument("opcodes must fit 9 bits and literals signed 6 bits");
    }
    return (a << 23) | ((static_cast<std::uint32_t>(lit_a) & 63u) << 17) |
           (b << 8) | ((static_cast<std::uint32_t>(lit_b) & 63u) << 2) | 2u;
}

namespace {

void swap_stack(RTX4000& c) {
    if (c.data.size() < 2) {
        throw Fault("data stack underflow");
    }
    std::swap(c.data.back(), c.data[c.data.size() - 2]);
    c.dhi[0] = c.data.back();
}

// Mirrors the Python `binary` helper: pop b (TOS), then a, push fn(a, b).
auto binary(std::function<std::uint32_t(std::uint32_t, std::uint32_t)> fn) {
    return [fn](RTX4000& c, std::int32_t) {
        std::uint32_t b = c.pop();
        std::uint32_t a = c.pop();
        c.push(fn(a, b));
    };
}

}  // namespace

void install_reference_subset(RTX4000& cpu) {
    const std::pair<std::uint32_t, Operation> bindings[] = {
        {0x00, {"NOP", [](RTX4000&, std::int32_t) {}}},
        {0x06, {"NOP_QUICK", [](RTX4000&, std::int32_t) {}}},
        {0x05, {"HALT", [](RTX4000& c, std::int32_t) { c.request_halt(); }}},
        {0x11, {"+", binary([](std::uint32_t a, std::uint32_t b) { return a + b; })}},
        {0x12, {"+_QUICK", binary([](std::uint32_t a, std::uint32_t b) { return a + b; })}},
        {0x16, {"<short>", [](RTX4000& c, std::int32_t v) { c.push(static_cast<std::uint32_t>(v)); }}},
        {0x18, {"<short>_QUICK", [](RTX4000& c, std::int32_t v) { c.push(static_cast<std::uint32_t>(v)); }}},
        {0x31, {"DROP", [](RTX4000& c, std::int32_t) { c.pop(); }}},
        {0x32, {"DROP_QUICK", [](RTX4000& c, std::int32_t) { c.pop(); }}},
        {0x33, {"DUP", [](RTX4000& c, std::int32_t) {
                    if (c.data.empty()) throw Fault("data stack underflow");
                    c.push(c.data.back());
                }}},
        {0x34, {"DUP_QUICK", [](RTX4000& c, std::int32_t) {
                    if (c.data.empty()) throw Fault("data stack underflow");
                    c.push(c.data.back());
                }}},
        {0x45, {"SWAP", [](RTX4000& c, std::int32_t) { swap_stack(c); }}},
        {0x46, {"SWAP_QUICK", [](RTX4000& c, std::int32_t) { swap_stack(c); }}},
    };
    for (const auto& [opcode, op] : bindings) {
        cpu.bind(opcode, {op});
    }
}

void install_example_words(RTX4000& cpu) {
    cpu.bind(0, {Operation{"nop", [](RTX4000&, std::int32_t) {}}});
    cpu.bind(1, {Operation{"literal", [](RTX4000& c, std::int32_t value) {
                     c.push(static_cast<std::uint32_t>(value));
                 }}});
    cpu.bind(2, {Operation{"add", binary([](std::uint32_t a, std::uint32_t b) { return a + b; })}});
    cpu.bind(3, {Operation{"dup", [](RTX4000& c, std::int32_t) {
                     if (c.data.empty()) throw Fault("data stack underflow");
                     c.push(c.data.back());
                 }}});
    cpu.bind(4, {Operation{"drop", [](RTX4000& c, std::int32_t) { c.pop(); }}});
    cpu.bind(5, {Operation{"swap", [](RTX4000& c, std::int32_t) { swap_stack(c); }}});
    cpu.bind(6, {Operation{"load", [](RTX4000& c, std::int32_t) { c.push(c.load_word(c.pop())); }, true}});
    cpu.bind(7, {Operation{"store", [](RTX4000& c, std::int32_t) {
                     // Pop order matters: address is TOS, value is next (as in Python).
                     std::uint32_t address = c.pop();
                     std::uint32_t value = c.pop();
                     c.store_word(address, value);
                 }, true}});
    cpu.bind(8, {Operation{"halt", [](RTX4000& c, std::int32_t) { c.request_halt(); }}});
}

}  // namespace rtx4000