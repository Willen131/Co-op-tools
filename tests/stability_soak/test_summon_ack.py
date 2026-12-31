# Purpose: structured, bounded Summon rejection diagnostics.
# Entry: unittest (no live named pipe or desktop).
# Scope: synthetic 20-byte kernel ACK framing, never payloads.
# Ownership: exact expected sequence and tool from caller.
# Thread: synchronous unit test.
# Failure: distinguish validated nonzero status from invalid wire response.
import struct
import unittest
import win


class SummonAck(unittest.TestCase):
    seq=0x12345678
    tool=14

    def wire(self, magic=b'COOP', version=1, opcode=32768, reserved=0, status=0,
             seq=None, size=0):
        return struct.pack('<4sHHHHII',magic,version,opcode,reserved,status,
                           self.seq if seq is None else seq,size)

    def test_success_and_validated_error(self):
        win.verify_summon_ack(self.wire(),self.tool,self.seq)
        for status in range(1,7):
            with self.subTest(status=status),self.assertRaises(win.SummonStatusError) as error:
                win.verify_summon_ack(self.wire(status=status),self.tool,self.seq)
            self.assertEqual((error.exception.tool,error.exception.status),(14,status))

    def test_untrusted_ack_is_not_status_evidence(self):
        for wire in (self.wire(magic=b'EVIL',status=6),self.wire(version=2,status=6),
                     self.wire(opcode=1,status=6),self.wire(reserved=1,status=6),
                     self.wire(seq=1,status=6),self.wire(size=1,status=6),
                     self.wire(status=65535),self.wire()[:-1],self.wire()+b'x'):
            with self.assertRaises(RuntimeError) as error:
                win.verify_summon_ack(wire,self.tool,self.seq)
            self.assertNotIsInstance(error.exception,win.SummonStatusError)
            self.assertNotIn('EVIL',str(error.exception))


if __name__ == '__main__':
    unittest.main()
