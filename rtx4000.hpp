#pragma once
// C++ translation of the BINAR / RTX 4000-family WISC CPU/32 core subset.
//
// Encoding and minimum timing follow Harris's preliminary BINAR Technical
// Reference. Bindings are software-defined microprograms, not a production
// ROM image. See README.md. Mirrors rtx4000.py: Fault maps to a C++
// exception, encode()'s ValueError checks map to std::invalid_argument.
#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace rtx4000 {

inline constexpr std::uint32_t MASK = 0xFFFFFFFFu;

// Sign-extend the low `bits` bits of `value` (BINAR signed literals).
std::int32_t signed_literal(std::uint32_t value, int bits);

class Fault : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class RTX4000;

// One micro-operation per clock. Memory micro-ops (bus=true) occupy two clocks.
struct Operation {
    std::string name;
    std::function<void(RTX4000&, std::int32_t)> action;
    bool bus = false;
};

class RTX4000 {
public:
    std::unordered_map<std::uint32_t, std::uint32_t> memory;
    std::unordered_map<std::uint16_t, std::vector<Operation>> rom;
    std::unordered_map<std::uint16_t, std::vector<Operation>> ram;
    std::vector<std::uint32_t> data;     // data stack, top = back
    std::vector<std::uint32_t> returns;  // return stack, top = back
    std::uint32_t nar = 0;
    std::array<std::uint32_t, 2> dhi{0, 0};  // DHI[0] mirrors TOS; DHI[1] secondary holding
    std::uint32_t addr = 0;
    std::array<std::uint32_t, 4> base{0, 0, 0, 0};
    std::uint64_t cycles = 0;
    std::uint64_t retired = 0;
    std::vector<std::tuple<std::uint64_t, std::string, std::uint32_t>> trace;
    bool halted = false;
    std::uint32_t stack_limit = 64;  // BINAR data and return stacks are each 64 entries
    std::uint32_t page = 0;          // bits 23..31 of call target

    std::uint32_t load_word(std::uint32_t address) const;
    void store_word(std::uint32_t address, std::uint32_t value);
    void push(std::uint32_t value);
    std::uint32_t pop();
    void push_return(std::uint32_t value);
    void bind(std::uint32_t opcode, std::vector<Operation> steps, bool writable = true);
    void tick();
    void run(std::uint64_t max_cycles);
    void request_halt() { halt_requested = true; }

private:
    const std::vector<Operation>& steps(std::uint32_t opcode) const;
    void decode(std::uint32_t word);
    void flow();
    void advance_step();

    bool halt_requested = false;
    std::optional<std::uint32_t> word;
    std::uint64_t elapsed = 0;
    std::vector<std::pair<std::uint32_t, std::int32_t>> decoded;  // (opcode, literal)
    std::size_t op_index = 0;
    std::size_t micro_index = 0;
    std::uint32_t bus_left = 0;
    std::optional<std::pair<Operation, std::int32_t>> pending_bus;
    std::optional<std::pair<std::uint32_t, std::uint32_t>> pending_flow;  // (control, field)
    std::uint32_t fetch_addr = 0;
};

// BINAR single-op format: 0=CALL, 1=EXIT, 3=JNEXT.
// CALL operand is a word-aligned byte target within the current 8 MiB page;
// EXIT/JNEXT operand is a signed 21-bit literal.
std::uint32_t encode(std::uint32_t opcode, std::int32_t operand = 0, std::uint32_t control = 3);

// BINAR TWO-OPS (control=2): A then B; signed 6-bit literals.
std::uint32_t encode_dual(std::uint32_t a, std::int32_t lit_a, std::uint32_t b, std::int32_t lit_b);

// Selected actual BINAR opcode IDs from Harris Opcode Reference. Simplified
// stack effects; timing beyond simple vs QUICK is not validated against the
// detailed microcode listing. Unsupported IDs remain unbound.
void install_reference_subset(RTX4000& cpu);

// Demonstration bindings only. Opcode numbers are NOT historical assignments.
void install_example_words(RTX4000& cpu);

}  // namespace rtx4000