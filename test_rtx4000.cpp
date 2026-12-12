// C++ test suite mirroring test_rtx4000.py. Build: make test
#include "rtx4000.hpp"

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

using namespace rtx4000;

namespace {

int g_checks = 0;
int g_failures = 0;

#define REQUIRE(cond)                                                        \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            ++g_failures;                                                    \
            std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << ": "      \
                      << #cond << "\n";                                      \
        }                                                                    \
    } while (0)

#define REQUIRE_EQ(a, b) REQUIRE((a) == (b))

template <typename F>
void require_fault(F f, const std::string& needle) {
    ++g_checks;
    try {
        f();
        ++g_failures;
        std::cerr << "FAIL: expected Fault containing '" << needle << "'\n";
    } catch (const Fault& e) {
        if (std::string(e.what()).find(needle) == std::string::npos) {
            ++g_failures;
            std::cerr << "FAIL: Fault message mismatch: " << e.what() << "\n";
        }
    }
}

template <typename F>
void require_invalid(F f) {
    ++g_checks;
    try {
        f();
        ++g_failures;
        std::cerr << "FAIL: expected std::invalid_argument\n";
    } catch (const std::invalid_argument&) {
    }
}

RTX4000 cpu(std::vector<std::uint32_t> program) {
    RTX4000 c;
    for (std::size_t i = 0; i < program.size(); ++i) {
        c.memory[4 * i] = program[i];
    }
    install_example_words(c);
    return c;
}

std::vector<std::uint32_t> stack(const std::vector<std::uint32_t>& values) {
    return values;
}

void test_two_clocks_call_exit() {
    auto c = cpu({encode(0, 8, 0), encode(8), encode(0, 0, 1)});
    c.tick();
    REQUIRE_EQ(c.cycles, 1u);
    REQUIRE_EQ(c.retired, 0u);
    REQUIRE_EQ(c.nar, 0u);
    c.tick();
    REQUIRE_EQ(c.cycles, 2u);
    REQUIRE_EQ(c.retired, 1u);
    REQUIRE_EQ(c.nar, 8u);
    REQUIRE(c.returns == stack({4u}));
    c.tick();
    c.tick();
    REQUIRE_EQ(c.cycles, 4u);
    REQUIRE_EQ(c.nar, 4u);
    REQUIRE(c.returns.empty());
    c.tick();
    c.tick();
    REQUIRE_EQ(c.cycles, 6u);
    REQUIRE_EQ(c.retired, 3u);
    REQUIRE(c.halted);
}

void test_dual_and_signed_literals() {
    auto c = cpu({encode_dual(1, -32, 1, 31), encode(2), encode(8)});
    c.tick();
    REQUIRE(c.data == stack({0xffffffe0u}));
    REQUIRE_EQ(c.retired, 0u);
    c.tick();
    REQUIRE(c.data == stack({0xffffffe0u, 31u}));
    REQUIRE_EQ(c.retired, 1u);
    REQUIRE_EQ(c.nar, 4u);
    c.tick();
    c.tick();
    REQUIRE(c.data == stack({0xffffffffu}));
    c.tick();
    c.tick();
    REQUIRE(c.halted);
    auto c2 = cpu({encode(1, -524288), encode(8)});
    c2.tick();
    c2.tick();
    REQUIRE(c2.data == stack({0xfff80000u}));
}

void test_page_and_multi_cycle_microprogram() {
    auto c = cpu({encode(0, 8, 0)});
    c.page = 1;
    c.tick();
    c.tick();
    REQUIRE_EQ(c.nar, (1u << 23) | 8u);
    auto c2 = cpu({encode(9), encode(8)});
    c2.bind(9, {Operation{"first", [](RTX4000& x, std::int32_t) { x.push(7); }},
                Operation{"second", [](RTX4000& x, std::int32_t) { x.push(8); }},
                Operation{"third", [](RTX4000& x, std::int32_t) { x.push(9); }}});
    for (int i = 0; i < 3; ++i) {
        c2.tick();
    }
    REQUIRE_EQ(c2.retired, 1u);
    REQUIRE_EQ(c2.nar, 4u);
    REQUIRE(c2.data == stack({7u, 8u, 9u}));
}

void test_data_bus_completion() {
    auto c = cpu({encode(6), encode(8)});
    c.memory[64] = 0x12345678u;
    c.push(64);
    c.tick();
    REQUIRE(c.data == stack({64u}));
    c.tick();
    REQUIRE(c.data == stack({0x12345678u}));
    REQUIRE_EQ(c.retired, 1u);
    REQUIRE_EQ(c.load_word(65), 0x12345678u);
    c.store_word(67, 0xabcdef01u);
    REQUIRE_EQ(c.memory[64], 0xabcdef01u);
}

void test_reference_opcode_subset() {
    RTX4000 c;
    c.memory = {{0, encode_dual(0x18, 7, 0x18, 9)},
                {4, encode(0x11)},
                {8, encode(0x05)}};
    install_reference_subset(c);
    c.run(6);
    REQUIRE(c.data == stack({16u}));
    REQUIRE_EQ(c.cycles, 6u);
    REQUIRE(c.halted);
}

void test_dhi_pair_mirrors_tos() {
    auto c = cpu({});
    REQUIRE_EQ(c.dhi[0], 0u);
    REQUIRE_EQ(c.dhi[1], 0u);
    c.push(0xDEAD);
    REQUIRE_EQ(c.dhi[0], 0xDEADu);
    REQUIRE_EQ(c.dhi[1], 0u);
    c.push(0xBEEF);
    REQUIRE_EQ(c.dhi[0], 0xBEEFu);
    c.pop();
    REQUIRE_EQ(c.dhi[0], 0xDEADu);
    c.pop();
    REQUIRE_EQ(c.dhi[0], 0u);
    // DHI[1] is a secondary holding register, independent of the stack
    c.dhi[1] = 0x1234;
    c.push(1);
    REQUIRE_EQ(c.dhi[0], 1u);
    REQUIRE_EQ(c.dhi[1], 0x1234u);
}

void test_stack_limits_and_underflow() {
    auto c = cpu({});
    for (std::uint32_t i = 0; i < 64; ++i) {
        c.push(i);
    }
    require_fault([&] { c.push(64); }, "overflow");
    for (int i = 0; i < 64; ++i) {
        c.pop();
    }
    require_fault([&] { c.pop(); }, "underflow");
    // return stack: 64 nested CALLs fit, the 65th overflows
    auto c3 = cpu({encode(0, 0, 0)});
    for (int i = 0; i < 64; ++i) {
        c3.tick();
        c3.tick();
    }
    require_fault([&] {
        c3.tick();
        c3.tick();
    }, "return stack overflow");
}

void test_dual_decode_is_fail_closed() {
    auto c = cpu({encode_dual(1, 0, 99, 0), encode(8)});
    c.bind(1, {Operation{"push1", [](RTX4000& x, std::int32_t) { x.push(1); }}});
    require_fault([&] { c.tick(); }, "unbound");
    REQUIRE(c.data.empty());
}

void test_fault_retry_is_non_atomic() {
    auto c = cpu({encode(4)});  // drop on empty stack
    require_fault([&] {
        c.tick();
        c.tick();
    }, "underflow");
    require_fault([&] { c.tick(); }, "underflow");  // stale micro-op retried
}

void test_bind_rom_readonly() {
    RTX4000 c;
    c.bind(1, {Operation{"a", [](RTX4000&, std::int32_t) {}}});
    c.bind(1, {Operation{"b", [](RTX4000&, std::int32_t) {}}});  // RAM overwrite allowed
    c.bind(2, {Operation{"rom", [](RTX4000&, std::int32_t) {}}}, false);
    require_fault([&] { c.bind(2, {Operation{"clash", [](RTX4000&, std::int32_t) {}}}); }, "ROM");
}

void test_page_top_nine_bits() {
    auto c = cpu({encode(0, 8, 0)});
    c.page = 511;
    c.tick();
    c.tick();
    REQUIRE_EQ(c.nar, (511u << 23) | 8u);
    REQUIRE(c.nar <= MASK);
}

void test_faults_and_budget() {
    auto c = cpu({encode(0, 0, 1)});
    c.tick();
    require_fault([&] { c.tick(); }, "return stack underflow");
    auto c2 = cpu({encode(15)});
    require_fault([&] { c2.tick(); }, "unbound");
    require_invalid([&] { encode(0, 3, 0); });
    require_invalid([&] { encode(0, 8 * 1024 * 1024, 0); });
    require_invalid([&] { encode(0, 0, 2); });
    require_invalid([&] { encode(0, 1 << 20, 3); });
    require_invalid([&] { encode_dual(0, -33, 0, 0); });
    auto c3 = cpu({encode(8)});
    require_fault([&] { c3.run(1); }, "budget");
    c3.run(1);
    REQUIRE(c3.halted);
}

}  // namespace

int main() {
    test_two_clocks_call_exit();
    test_dual_and_signed_literals();
    test_page_and_multi_cycle_microprogram();
    test_data_bus_completion();
    test_reference_opcode_subset();
    test_dhi_pair_mirrors_tos();
    test_stack_limits_and_underflow();
    test_dual_decode_is_fail_closed();
    test_fault_retry_is_non_atomic();
    test_bind_rom_readonly();
    test_page_top_nine_bits();
    test_faults_and_budget();
    std::cout << (g_failures ? "FAILED" : "OK") << ": " << g_checks << " checks, "
              << g_failures << " failures\n";
    return g_failures ? 1 : 0;
}