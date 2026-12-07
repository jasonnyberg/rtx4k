import unittest

from rtx4000 import RTX4000, Operation, Fault, encode, encode_dual, install_example_words, install_reference_subset


class CoreTests(unittest.TestCase):
    def cpu(self, program):
        cpu = RTX4000(memory={4*i: word for i, word in enumerate(program)})
        install_example_words(cpu)
        return cpu

    def test_two_clocks_call_exit(self):
        cpu = self.cpu([encode(0, 8, 0), encode(8), encode(0, 0, 1)])
        cpu.tick()
        self.assertEqual((cpu.cycles, cpu.retired, cpu.nar), (1, 0, 0))
        cpu.tick()
        self.assertEqual((cpu.cycles, cpu.retired, cpu.nar, cpu.returns), (2, 1, 8, [4]))
        cpu.tick(); cpu.tick()
        self.assertEqual((cpu.cycles, cpu.nar, cpu.returns), (4, 4, []))
        cpu.tick(); cpu.tick()
        self.assertEqual((cpu.cycles, cpu.retired, cpu.halted), (6, 3, True))

    def test_dual_and_signed_literals(self):
        cpu = self.cpu([encode_dual(1, -32, 1, 31), encode(2), encode(8)])
        cpu.tick()
        self.assertEqual((cpu.data, cpu.retired), ([0xffffffe0], 0))
        cpu.tick()
        self.assertEqual((cpu.data, cpu.retired, cpu.nar), ([0xffffffe0, 31], 1, 4))
        cpu.tick(); cpu.tick()
        self.assertEqual(cpu.data, [0xffffffff])
        cpu.tick(); cpu.tick()
        self.assertTrue(cpu.halted)
        cpu = self.cpu([encode(1, -524288), encode(8)])
        cpu.tick(); cpu.tick()
        self.assertEqual(cpu.data, [0xfff80000])

    def test_page_and_multi_cycle_microprogram(self):
        cpu = self.cpu([encode(0, 8, 0)])
        cpu.page = 1
        cpu.tick(); cpu.tick()
        self.assertEqual(cpu.nar, (1 << 23) | 8)
        cpu = self.cpu([encode(9), encode(8)])
        cpu.bind(9, Operation('first', lambda c, f: c.push(7)),
                    Operation('second', lambda c, f: c.push(8)),
                    Operation('third', lambda c, f: c.push(9)))
        for _ in range(3):
            cpu.tick()
        self.assertEqual((cpu.retired, cpu.nar, cpu.data), (1, 4, [7, 8, 9]))

    def test_data_bus_completion(self):
        cpu = self.cpu([encode(6), encode(8)])
        cpu.memory[64] = 0x12345678
        cpu.push(64)
        cpu.tick()
        self.assertEqual(cpu.data, [64])
        cpu.tick()
        self.assertEqual((cpu.data, cpu.retired), ([0x12345678], 1))
        self.assertEqual(cpu.load_word(65), 0x12345678)
        cpu.store_word(67, 0xabcdef01)
        self.assertEqual(cpu.memory[64], 0xabcdef01)

    def test_reference_opcode_subset(self):
        cpu = RTX4000(memory={0: encode_dual(0x18, 7, 0x18, 9),
                              4: encode(0x11), 8: encode(0x05)})
        install_reference_subset(cpu)
        cpu.run(6)
        self.assertEqual((cpu.data, cpu.cycles, cpu.halted), ([16], 6, True))

    def test_faults_and_budget(self):
        cpu = self.cpu([encode(0, 0, 1)])
        cpu.tick()
        with self.assertRaisesRegex(Fault, 'return stack underflow'):
            cpu.tick()
        cpu = self.cpu([encode(15)])
        with self.assertRaisesRegex(Fault, 'unbound'):
            cpu.tick()
        for args in [(0, 3, 0), (0, 8*1024*1024, 0), (0, 0, 2), (0, 1<<20, 3)]:
            with self.subTest(args=args), self.assertRaises(ValueError):
                encode(*args)
        with self.assertRaises(ValueError):
            encode_dual(0, -33, 0, 0)
        cpu = self.cpu([encode(8)])
        with self.assertRaisesRegex(Fault, 'budget'):
            cpu.run(1)
        cpu.run(1)
        self.assertTrue(cpu.halted)


if __name__ == '__main__':
    unittest.main()
