"""Cycle-stepped BINAR / RTX 4000-family WISC CPU/32 core subset.

Encoding and minimum timing follow Harris's preliminary BINAR Technical Reference.
Bindings are software-defined microprograms, not a production ROM image. See README.
"""
from __future__ import annotations

from dataclasses import dataclass, field
from typing import Callable

MASK = 0xFFFFFFFF


def signed(value: int, bits: int) -> int:
    value &= (1 << bits) - 1
    return value - (1 << bits) if value & (1 << (bits - 1)) else value


class Fault(RuntimeError):
    pass


@dataclass(frozen=True)
class Operation:
    """One micro-operation per clock. Memory micro-ops occupy two clocks."""
    name: str
    action: Callable[["RTX4000", int], None]
    bus: bool = False


@dataclass
class RTX4000:
    memory: dict[int, int] = field(default_factory=dict)
    rom: dict[int, tuple[Operation, ...]] = field(default_factory=dict)
    ram: dict[int, tuple[Operation, ...]] = field(default_factory=dict)
    data: list[int] = field(default_factory=list)
    returns: list[int] = field(default_factory=list)
    nar: int = 0
    dhi: list[int] = field(default_factory=lambda: [0, 0])  # DHI[0]/DHI[1] pair; DHI[0] mirrors TOS
    addr: int = 0
    base: list[int] = field(default_factory=lambda: [0, 0, 0, 0])
    cycles: int = 0
    retired: int = 0
    trace: list[tuple[int, str, int]] = field(default_factory=list)
    halted: bool = False
    stack_limit: int = 64  # BINAR data and return stacks are each 64 entries
    page: int = 0  # bits 23..31 of call target
    _halt_requested: bool = False
    _word: int | None = None
    _elapsed: int = 0
    _decoded: list[tuple[int, int]] = field(default_factory=list)
    _op_index: int = 0
    _micro_index: int = 0
    _bus_left: int = 0
    _pending_bus: tuple[Operation, int] | None = None
    _pending_flow: tuple[int, int] | None = None
    _fetch_addr: int = 0

    def __post_init__(self) -> None:
        if not 1 <= self.stack_limit <= 64:
            raise ValueError("stack_limit must be 1..64")

    def load_word(self, address: int) -> int:
        address &= MASK & ~3  # BINAR word operations ignore low address bits
        if address not in self.memory:
            raise Fault(f"unmapped word address {address:#x}")
        return self.memory[address] & MASK

    def store_word(self, address: int, value: int) -> None:
        self.memory[address & MASK & ~3] = value & MASK

    def push(self, value: int) -> None:
        if len(self.data) >= self.stack_limit:
            raise Fault("data stack overflow (paging/interrupt not modeled)")
        self.data.append(value & MASK)
        self.dhi[0] = self.data[-1]

    def pop(self) -> int:
        if not self.data:
            raise Fault("data stack underflow")
        value = self.data.pop()
        self.dhi[0] = self.data[-1] if self.data else 0
        return value

    def push_return(self, value: int) -> None:
        if len(self.returns) >= self.stack_limit:
            raise Fault("return stack overflow (paging/interrupt not modeled)")
        self.returns.append(value & MASK)

    def bind(self, opcode: int, *steps: Operation, writable: bool = True) -> None:
        if not 0 <= opcode < 512 or not 1 <= len(steps) <= 512:
            raise ValueError("opcode must be 9-bit; microprogram must have 1..512 steps")
        if opcode in self.rom and writable:
            raise Fault("cannot overwrite ROM")
        (self.ram if writable else self.rom)[opcode] = tuple(steps)

    def _steps(self, opcode: int) -> tuple[Operation, ...]:
        if opcode in self.ram:
            return self.ram[opcode]
        if opcode in self.rom:
            return self.rom[opcode]
        raise Fault(f"unbound opcode {opcode} (no historical ROM image supplied)")

    def _decode(self, word: int) -> None:
        control = word & 3
        field = (word >> 2) & 0x1FFFFF
        self._pending_flow = (control, field)
        if control == 2:  # TWO-OPS: A then B, each with signed six-bit literal
            self._decoded = [((word >> 23) & 511, signed(word >> 17, 6)),
                             ((word >> 8) & 511, signed(word >> 2, 6))]
        else:
            # CALL has an address; EXIT/JNEXT have a signed 21-bit literal.
            self._decoded = [((word >> 23) & 511,
                              field if control == 0 else signed(field, 21))]
        self._op_index = self._micro_index = self._bus_left = 0
        for opcode, _ in self._decoded:
            self._steps(opcode)

    def _flow(self) -> None:
        control, field = self._pending_flow  # type: ignore[misc]
        sequential = (self._fetch_addr + 4) & MASK
        if control == 0:  # CALL
            self.push_return(sequential)
            self.nar = ((self.page & 511) << 23) | (field << 2)
        elif control == 1:  # EXIT
            if not self.returns:
                raise Fault("return stack underflow")
            self.nar = self.returns.pop()
        elif control in (2, 3):  # TWO-OPS / JNEXT
            self.nar = sequential
        else:
            raise AssertionError(control)
        self.retired += 1
        self._word = None
        self._decoded = []
        self._pending_flow = None
        if self._halt_requested:
            self.halted = True

    def tick(self) -> None:
        """Advance one clock: execute at most one micro-op; minimum 2 clocks/opcode."""
        if self.halted:
            raise Fault("halted")
        self.cycles += 1
        if self._word is None:
            self._fetch_addr = self.nar
            self._word = self.load_word(self.nar)
            self._decode(self._word)
            self._elapsed = 0
        self._elapsed += 1
        if self._bus_left:
            self._bus_left -= 1
            event = "data-complete"
            if not self._bus_left:
                micro, field = self._pending_bus  # type: ignore[misc]
                micro.action(self, field)
                self._pending_bus = None
                self._advance_step()
        elif self._op_index < len(self._decoded):
            opcode, field = self._decoded[self._op_index]
            micro = self._steps(opcode)[self._micro_index]
            event = micro.name
            if micro.bus:
                self._pending_bus = (micro, field)
                self._bus_left = 1
            else:
                micro.action(self, field)
                self._advance_step()
        else:
            event = "idle"
        self.trace.append((self.cycles, event, self._fetch_addr))
        if self._elapsed >= 2 and self._op_index == len(self._decoded) and not self._bus_left:
            self._flow()

    def _advance_step(self) -> None:
        opcode, _ = self._decoded[self._op_index]
        self._micro_index += 1
        if self._micro_index == len(self._steps(opcode)):
            self._micro_index = 0
            self._op_index += 1

    def run(self, max_cycles: int) -> None:
        for _ in range(max_cycles):
            if self.halted:
                return
            self.tick()
        if not self.halted:
            raise Fault(f"cycle budget exhausted at clock {self.cycles}")


def encode(opcode: int, operand: int = 0, control: int = 3) -> int:
    """BINAR single-op format: 0=CALL, 1=EXIT, 3=JNEXT.

    CALL operand is a word-aligned byte target within the current 8 MiB
    page; EXIT/JNEXT operand is a signed 21-bit literal.
    """
    if not 0 <= opcode < 512 or control not in (0, 1, 3):
        raise ValueError("invalid opcode/control")
    if control == 0:
        if operand & 3 or not 0 <= operand < (1 << 23):
            raise ValueError("CALL target must be aligned and within an 8 MiB page")
        field = operand >> 2
    else:
        if not -(1 << 20) <= operand < (1 << 20):
            raise ValueError("literal must fit signed 21 bits")
        field = operand & 0x1FFFFF
    return (opcode << 23) | (field << 2) | control


def encode_dual(a: int, lit_a: int, b: int, lit_b: int) -> int:
    """BINAR TWO-OPS (control=2): A then B; signed 6-bit literals."""
    if not 0 <= a < 512 or not 0 <= b < 512 or not all(-32 <= x <= 31 for x in (lit_a, lit_b)):
        raise ValueError("opcodes must fit 9 bits and literals signed 6 bits")
    return (a << 23) | ((lit_a & 63) << 17) | (b << 8) | ((lit_b & 63) << 2) | 2


def install_reference_subset(cpu: RTX4000) -> None:
    """Selected actual BINAR opcode IDs from Harris Opcode Reference.

    Simplified stack effects; timing beyond simple vs QUICK is not validated
    against the detailed microcode listing. Unsupported IDs remain unbound.
    """
    def binary(fn):
        def action(c, value):
            b, a = c.pop(), c.pop()
            c.push(fn(a, b))
        return action

    bindings = {
        0x00: ("NOP", lambda c, v: None),
        0x06: ("NOP_QUICK", lambda c, v: None),
        0x05: ("HALT", lambda c, v: setattr(c, "_halt_requested", True)),
        0x11: ("+", binary(lambda a, b: a + b)),
        0x12: ("+_QUICK", binary(lambda a, b: a + b)),
        0x16: ("<short>", lambda c, v: c.push(v)),
        0x18: ("<short>_QUICK", lambda c, v: c.push(v)),
        0x31: ("DROP", lambda c, v: c.pop()),
        0x32: ("DROP_QUICK", lambda c, v: c.pop()),
        0x33: ("DUP", lambda c, v: c.push(c.data[-1])),
        0x34: ("DUP_QUICK", lambda c, v: c.push(c.data[-1])),
        0x45: ("SWAP", lambda c, v: _swap(c)),
        0x46: ("SWAP_QUICK", lambda c, v: _swap(c)),
    }
    for opcode, (name, action) in bindings.items():
        cpu.bind(opcode, Operation(name, action))


def install_example_words(cpu: RTX4000) -> None:
    """Demonstration bindings only. Opcode numbers are NOT historical assignments."""
    def binary(fn):
        def action(c, lit):
            b, a = c.pop(), c.pop()
            c.push(fn(a, b))
        return action

    cpu.bind(0, Operation("nop", lambda c, lit: None))
    cpu.bind(1, Operation("literal", lambda c, value: c.push(value)))
    cpu.bind(2, Operation("add", binary(lambda a, b: a + b)))
    cpu.bind(3, Operation("dup", lambda c, lit: c.push(c.data[-1])))
    cpu.bind(4, Operation("drop", lambda c, lit: c.pop()))
    cpu.bind(5, Operation("swap", lambda c, field: _swap(c)))
    cpu.bind(6, Operation("load", lambda c, lit: c.push(c.load_word(c.pop())), bus=True))
    cpu.bind(7, Operation("store", lambda c, lit: c.store_word(c.pop(), c.pop()), bus=True))
    cpu.bind(8, Operation("halt", lambda c, field: setattr(c, "_halt_requested", True)))


def _swap(c: RTX4000) -> None:
    if len(c.data) < 2:
        raise Fault("data stack underflow")
    c.data[-1], c.data[-2] = c.data[-2], c.data[-1]
    c.dhi[0] = c.data[-1]
