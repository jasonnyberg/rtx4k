# BINAR / RTX 4000-family WISC simulator

**Status: partial implementation.** This is a runnable cycle-stepped architectural subset based on Harris's preliminary **BINAR Technical Reference**, not a validated cycle-accurate simulator for a production RTX 4000. The BINAR document calls the 32-bit chip a prototype core for a future commercial processor. Koopman's RTX 32P is an earlier, **different encoding**; its flow-control bits must not be substituted for BINAR's.

Primary sources:
- [Harris BINAR Technical Reference, preliminary v0.0](https://users.ece.cmu.edu/~koopman/forth/Binar_TechRef.pdf), §2.1, §2.3 and Figure 2-2 (instruction layout, 64-entry stacks, timing, microcode mix).
- [Harris BINAR Opcode Reference, preliminary v0.0](https://users.ece.cmu.edu/~koopman/forth/Binar_OpcodeRef.pdf) (selected genuine opcode numbers and QUICK variants).

## Implemented

- BINAR 32-bit instruction layouts: single 9-bit opcode (bits 31–23), address/signed literal (22–2), control (1–0); `00` CALL, `01` EXIT, `11` JNEXT. `10` TWO-OPS is a pair of 9-bit opcodes with two signed 6-bit literals, A executed before B. `encode` and `encode_dual` build these words.
- NAR, PAGE register (top nine bits of CALL target), return-address push/pop, 32-bit stack arithmetic, two separately bounded 64-word stacks, DHI[0..1] register pair (DHI[0] mirrors top-of-stack; DHI[1] is a secondary holding register available to microprogram bindings), word memory with low two address bits ignored on word accesses.
- `tick()` and a per-clock trace. Two-clock **minimum** per instruction, one microstep per clock, two-clock data bus operations, multi-step bound opcodes, and explicit faults for unbound opcodes/unmapped memory.

## Limitations

The **actual 32-bit microcode word interpreter is not implemented**: no ROM contents, microbranch sequencer, register/stack read-latch latency, memory-controller waveforms, interrupt/paging, byte/halfword loads, ASIC/host interfaces, or production reference-trace comparison. The 21-bit literal of EXIT/JNEXT is decoded and passed to the opcode callback, but the sequencer ignores it: EXIT pops the return stack and JNEXT falls through sequentially. Faults are non-atomic: a fault raised mid-instruction (e.g. stack underflow inside a micro-op) leaves the partially executed instruction in place, and the next `tick()` re-executes the failed micro-op. `install_reference_subset` binds **13 real opcode IDs** from the opcode reference to simplified stack effects; its timing beyond the two-clock minimum is not verified against the published microcode. Opcode numbers in `install_example_words` are **illustrative assignments**, not BINAR ROM numbers. Callback-based microprograms and fetch/execute overlap deliberately abstract the Harris pipeline, so this simulator is **not cycle-accurate to silicon**, despite offering deterministic cycle counts for its modeled operations. Call/return state takes effect at retirement in this model; real control sequencing may differ. Some historical operations take more than their modeled example counterpart. Completing a faithful simulator requires the actual ROM listing or microcode image, implementing the 32-bit horizontal microinstruction fields, and comparison against hardware traces.

## Use

```sh
python -m unittest discover -v
```

A C++ translation of the same simulation lives in `rtx4000.hpp` / `rtx4000.cpp`
(mirrors the Python module; `Fault` maps to a C++ exception, `encode`/`encode_dual`
validation to `std::invalid_argument`). Build and run its mirrored test suite with:

```sh
make test
```

```python
from rtx4000 import RTX4000, encode, encode_dual, install_reference_subset
cpu = RTX4000(memory={
    0: encode_dual(0x18, 7, 0x18, 9),  # <short> QUICK 7 and 9
    4: encode(0x11),                   # + with JNEXT
    8: encode(0x05),                   # HALT
})
install_reference_subset(cpu)
cpu.run(6)
assert cpu.data == [16] and cpu.cycles == 6 and cpu.halted
```

`encode(opcode, operand, control)` uses a **byte target within the current 8 MiB page** for CALL (`control=0`) and signed 21-bit literals for EXIT/JNEXT (`control=1/3`). `encode_dual(a, lit_a, b, lit_b)` uses signed 6-bit literals. Bind opcodes with `cpu.bind(opcode, Operation(name, callback, bus=False), ...)`; callbacks receive `(cpu, signed_literal)` for non-CALL instructions. `bus=True` completes the action on the second clock. Use `cpu.trace` to inspect modeled cycle events.
