"""Exercise negative controls without booting another VM."""
import contextlib
import io
import sys
import unittest
from unittest.mock import patch

import qemu_vm_validation as runner


REPORT = """POLL_COPY_OUT_SELFTEST PASS
UACCESS_SELFTEST PASS
UACCESS_FATAL_SELFTEST fault=0x401000 recovered=2 unmatched=0
= Page fault caught =
Faulting address: 0x401000
Error code: 0x0 (present=no, write=no, user=no)
Fault RIP: 0xffffffff8001565e
Saved RFLAGS snapshot: 0x2
[INFO] System halted.
"""


class UaccessRunnerTest(unittest.TestCase):
    def test_fatal_report(self):
        instruction = 0xffffffff8001565e
        runner.validate_fault_report(REPORT, instruction, 'serial.log')
        for old, new in (
            ('8001565e', '80015668'),
            ('recovered=2', 'recovered=0'),
            ('unmatched=0', 'unmatched=1'),
            ('fault=0x401000', 'fault=0x400000'),
            ('user=no', 'user=yes'),
            ('UACCESS_SELFTEST PASS', ''),
            ('System halted.', ''),
            ('System halted.', 'System halted.\ncontinued'),
        ):
            with self.subTest(old=old, new=new), self.assertRaises(AssertionError):
                runner.validate_fault_report(REPORT.replace(old, new), instruction, 'serial.log')

    def test_decimal_stress_arguments(self):
        with patch.object(sys, 'argv', ['runner', '--uaccess-stress', '010:0100']), \
                patch.object(runner, 'run_guest') as run:
            runner.main()
            self.assertEqual(run.call_args.args[0].uaccess_stress, '10:100')

    def test_invalid_stress_arguments(self):
        for value in ('0:10', '1:3', '1:1000001', '18446744073709551616:4', '1:08x'):
            with self.subTest(value=value), patch.object(sys, 'argv', ['runner', '--uaccess-stress', value]), \
                    patch.object(runner, 'run_guest') as run, contextlib.redirect_stderr(io.StringIO()):
                with self.assertRaises(SystemExit) as error:
                    runner.main()
                self.assertEqual(error.exception.code, 2)
                run.assert_not_called()


if __name__ == '__main__':
    unittest.main()
