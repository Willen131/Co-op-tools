# Purpose: fail-closed native bridge framing and fixed-operation state machine
# Entry: python -I -B tests/ux_capture/test_native_bridge.py
# Scope: pure mock transport only; no real handles, process, desktop or input
# Thread: single sequential opcode stream
# Ownership: fabricated identities, timestamps and bytes only
# Failure: reject unknown operations, corrupted framing and stale tickets
import struct
import sys
import unittest
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0,str(Path(__file__).resolve().parent))
import native_bridge as nb


class Transport:
    def __init__(self):
        self.writes=[]
        self.reads=[]
        self.queued=bytearray()
        self.mutate=lambda header,body:(header,body)
        self.pending=None
        self.focus_identity=(30,40,50,123,100,200,300,0,0,32,32)
        self.prepare_status=0
        self.handoff_status=0
        self.pregrant_status=0

    def write(self,data,deadline):
        magic,version,op,seq,n=struct.unpack_from('<4sHHII',data)
        self.writes.append((op,seq,data[16:],deadline))
        if (magic,version,n)!=(b'WU02',1,len(data)-16):
            raise AssertionError('bad outgoing frame')
        body=data[16:]
        if op in (1,2):
            reply=struct.pack('<4I4Q4i',0,*self.focus_identity)
        elif op==3:
            action,tick=struct.unpack('<II',body)
            self.pending=seq
            reply=struct.pack('<8I5Q8I8Q2Q',self.prepare_status,action,30,40,50,8,0,tick,
                              123,seq,1,200,100,*([0]*8),*([0]*8),0,0)
        elif op==4:
            (ticket,)=struct.unpack('<I',body)
            reply=struct.pack('<8I6Q8B24B',0,4,8,8,8,0,100,101,ticket,5,6,100,101,7,
                              *([1]*8),*([0]*24))
        elif op==7:
            (mode,)=struct.unpack('<I',body)
            pregrant=(self.pregrant_status,5 if self.pregrant_status==2 else 0,50,self.pending,300,123,4) if mode==1 else (0,)*7
            reply=struct.pack('<4I5Q4I3Q',mode,self.handoff_status,50,5 if self.handoff_status==2 else 0,
                              300,123,123,120,101 if mode==1 else 0,*pregrant)
        elif op in (5,6):
            reply=struct.pack('<I',0)
        else:
            raise AssertionError('arbitrary opcode')
        header=(b'WU02',1,op|0x8000,seq,len(reply))
        header,reply=self.mutate(header,reply)
        self.queued.extend(struct.pack('<4sHHII',*header)+reply)

    def read_exact(self,n,deadline):
        self.reads.append((n,deadline))
        data=bytes(self.queued[:n])
        del self.queued[:n]
        return data


class ProtocolTests(unittest.TestCase):
    def setUp(self):
        self.transport=Transport()
        self.protocol=nb.Protocol(self.transport.write,self.transport.read_exact,clock=lambda:100.)

    def ready(self):
        self.assertEqual(self.protocol.hello(),(30,40,50,123))
        self.assertEqual(self.protocol.births,(100,200,300))
        self.assertEqual(self.protocol.bounds,(0,0,32,32))

    def test_exact_hello_focus_ticket_send_cancel_stop_frames(self):
        self.ready()
        self.assertEqual(self.protocol.focus(),(30,40,50,123))
        prepared=self.protocol.prepare(4,100)
        self.assertEqual(len(prepared),184)
        self.assertEqual(struct.unpack_from('<Q',prepared,40)[0],3)
        sent=self.protocol.send(3)
        self.assertEqual(len(sent),112)
        self.assertEqual(struct.unpack_from('<Q',sent,32)[0],3)
        self.protocol.prepare(1,101)
        self.protocol.cancel(5)
        self.protocol.stop()
        expected=[(1,1,b''),(2,2,b''),(3,3,struct.pack('<II',4,100)),
                  (4,4,struct.pack('<I',3)),(3,5,struct.pack('<II',1,101)),
                  (5,6,struct.pack('<I',5)),(6,7,b'')]
        self.assertEqual([row[:3] for row in self.transport.writes],expected)
        self.assertTrue(all(deadline>100 for *_,deadline in self.transport.writes))
        self.assertEqual([n for n,_ in self.transport.reads],
                         [16,64,16,64,16,184,16,112,16,184,16,4,16,4])
        with self.assertRaises(RuntimeError):
            self.protocol.focus()
        self.assertEqual(len(self.transport.writes),7)

    def test_corrupt_magic_version_opcode_sequence_size_never_retries(self):
        for index,bad in ((0,b'NOPE'),(1,2),(2,0x8003),(3,2),(4,65)):
            with self.subTest(index=index):
                transport=Transport()
                protocol=nb.Protocol(transport.write,transport.read_exact,clock=lambda:100.)
                def mutate(header,body):
                    header=list(header);header[index]=bad
                    return header,body
                transport.mutate=mutate
                with self.assertRaises(RuntimeError):
                    protocol.hello()
                transport.mutate=lambda header,body:(header,body)
                with self.assertRaises(RuntimeError):
                    protocol.hello()
                self.assertEqual(len(transport.writes),1)

    def test_truncated_reply_latches_failure(self):
        self.transport.mutate=lambda header,body:(header,body[:-1])
        with self.assertRaises(RuntimeError):
            self.protocol.hello()
        self.transport.mutate=lambda header,body:(header,body)
        with self.assertRaises(RuntimeError):
            self.protocol.hello()
        self.assertEqual(len(self.transport.writes),1)

    def test_focus_cannot_change_native_anchor_or_process_birth(self):
        self.ready()
        for field,new in ((3,999),(4,900)):
            with self.subTest(field=field):
                identity=list(self.transport.focus_identity)
                identity[field]=new
                self.transport.focus_identity=tuple(identity)
                with self.assertRaises(RuntimeError):
                    self.protocol.focus()
                break

    def test_arbitrary_physical_action_or_tick_rejected_before_write(self):
        for action,tick in ((0,100),(6,100),(True,100),(4,-1),(4,2**32),(4,True)):
            with self.subTest(action=action,tick=tick):
                transport=Transport()
                protocol=nb.Protocol(transport.write,transport.read_exact,clock=lambda:100.)
                protocol.hello()
                with self.assertRaises(RuntimeError):
                    protocol.prepare(action,tick)
                self.assertEqual(len(transport.writes),1)

    def test_stale_send_or_cancel_never_dispatched(self):
        for operation in ('send','cancel'):
            with self.subTest(operation=operation):
                transport=Transport()
                protocol=nb.Protocol(transport.write,transport.read_exact,clock=lambda:100.)
                protocol.hello()
                protocol.prepare(4,100)
                with self.assertRaises(RuntimeError):
                    getattr(protocol,operation)(1)
                self.assertEqual(len(transport.writes),2)

    def test_duplicated_ticket_and_bad_returned_identity_rejected(self):
        self.ready()
        self.protocol.prepare(4,100)
        with self.assertRaises(RuntimeError):
            self.protocol.prepare(4,101)
        self.assertEqual(len(self.transport.writes),2)
        transport=Transport()
        protocol=nb.Protocol(transport.write,transport.read_exact,clock=lambda:100.)
        protocol.hello()
        def changed_ticket(header,body):
            data=bytearray(body)
            struct.pack_into('<Q',data,40,999)
            return header,bytes(data)
        transport.mutate=changed_ticket
        with self.assertRaises(RuntimeError):
            protocol.prepare(4,100)
        self.assertEqual(len(transport.writes),2)

    def test_shell_handoffs_are_fixed_and_one_shot(self):
        self.ready()
        with self.assertRaises(RuntimeError): self.protocol.handoff(1)
        with self.assertRaises(RuntimeError): self.protocol.handoff(3)
        self.protocol.focus()
        row=self.protocol.handoff(2)
        self.assertEqual((row['mode'],row['target_pid'],row['target_birth'],row['status']),(2,50,300,0))
        with self.assertRaises(RuntimeError): self.protocol.handoff(2)
        # The test transport emulates a search send rather than the default picker body.
        self.protocol.prepare(1,100)
        def search(header,body):
            if header[2]==0x8004:
                data=bytearray(body)
                struct.pack_into('<I',data,4,1)
                struct.pack_into('<Q',data,72,101)
                body=bytes(data)
            return header,body
        self.transport.mutate=search
        self.protocol.send(self.protocol.pending[0])
        row=self.protocol.handoff(1)
        self.assertEqual((row['mode'],row['receipt_qpc'],row['grant_qpc']),(1,101,120))
        self.assertEqual((row['pregrant_status'],row['pregrant_winerror'],row['pregrant_target_pid'],
                          row['pregrant_prepare_sequence'],row['pregrant_target_birth'],
                          row['pregrant_owner_anchor'],row['pregrant_qpc']),(0,0,50,self.transport.pending,300,123,4))
        with self.assertRaises(RuntimeError): self.protocol.handoff(1)

    def pregrant_search(self):
        self.ready()
        self.protocol.prepare(1,100)
        def search(header,body):
            if header[2]==0x8004:
                data=bytearray(body)
                struct.pack_into('<I',data,4,1)
                struct.pack_into('<Q',data,72,101)
                body=bytes(data)
            return header,body
        self.transport.mutate=search
        self.protocol.send(self.protocol.pending[0])

    def test_pregrant_must_match_same_search_ticket_and_precede_native_send(self):
        for index,bad in ((9,1),(10,5),(11,999),(12,999),(13,301),(14,124),(15,0),(15,6)):
            with self.subTest(field=index,bad=bad):
                self.setUp()
                self.pregrant_search()
                def mutate(header,body):
                    if header[2]==0x8007:
                        fields=list(struct.unpack('<4I5Q4I3Q',body))
                        fields[index]=bad
                        body=struct.pack('<4I5Q4I3Q',*fields)
                    return header,body
                self.transport.mutate=mutate
                with self.assertRaisesRegex(RuntimeError,'invalid search pregrant'):
                    self.protocol.handoff(1)
                self.assertTrue(self.protocol.failed)

    def test_denied_pregrant_cannot_accompany_successful_send(self):
        self.pregrant_search()
        self.transport.pregrant_status=2
        with self.assertRaisesRegex(RuntimeError,'invalid search pregrant'):
            self.protocol.handoff(1)
        self.assertTrue(self.protocol.failed)

    def test_ocr_must_not_carry_search_pregrant(self):
        self.ready(); self.protocol.focus()
        def mutate(header,body):
            fields=list(struct.unpack('<4I5Q4I3Q',body))
            fields[15]=4
            return header,struct.pack('<4I5Q4I3Q',*fields)
        self.transport.mutate=mutate
        with self.assertRaisesRegex(RuntimeError,'unexpected OCR pregrant'):
            self.protocol.handoff(2)

    def test_shell_handoff_denial_is_recorded_and_not_retried(self):
        self.ready()
        self.protocol.focus()
        self.transport.handoff_status=2
        row=self.protocol.handoff(2)
        self.assertEqual((row['status'],row['winerror']),(2,5))
        with self.assertRaises(RuntimeError): self.protocol.handoff(2)

    def test_shell_handoff_foreign_process_rejected(self):
        self.ready()
        self.protocol.focus()
        def mutate(header,body):
            data=bytearray(body)
            struct.pack_into('<I',data,8,600)
            return header,bytes(data)
        self.transport.mutate=mutate
        with self.assertRaises(RuntimeError): self.protocol.handoff(2)
        with self.assertRaises(RuntimeError): self.protocol.focus()

    def test_validated_native_prepare_failure_returned_without_send_ticket(self):
        self.ready()
        self.transport.prepare_status=1
        response=self.protocol.prepare(4,100)
        self.assertEqual(struct.unpack_from('<I',response)[0],1)
        with self.assertRaises(RuntimeError):
            self.protocol.send(2)
        self.assertEqual(len(self.transport.writes),2)



class BridgeStartupTests(unittest.TestCase):
    def test_ready_receipt_binds_exact_process_birth_and_controller_anchor_before_grant(self):
        pid,birth,hwnd=431,708,901
        good=(b'WUQ1',1,pid,769,birth,hwnd)
        for index,value in [(None,None),(0,b'WUQ2'),(1,2),(2,pid+1),(3,0),(4,birth-1),(5,hwnd+1)]:
            fields=list(good)
            if index is not None: fields[index]=value
            wire=struct.pack('<4sIIIQQ',*fields)
            calls=[]
            def check_thread(tid): calls.append(('verified',tid))
            def grant(p): calls.append(('grant',p))
            if index is None:
                nb.grant_ready(wire,pid,birth,hwnd,check_thread,grant)
                self.assertEqual(calls,[('verified',769),('grant',pid)])
            else:
                with self.assertRaises(RuntimeError):
                    nb.grant_ready(wire,pid,birth,hwnd,check_thread,grant)
                self.assertEqual(calls,[])

    def test_lost_anchor_or_failed_exact_grant_is_never_retried(self):
        wire=struct.pack('<4sIIIQQ',b'WUQ1',1,431,769,708,901)
        for lost in (False,True):
            calls=[]
            def guard(t):
                if lost: raise RuntimeError('foreign owner')
            def denied(p):
                calls.append(p)
                raise OSError('denied')
            with self.assertRaises((OSError,RuntimeError)):
                nb.grant_ready(wire,431,708,901,guard,denied)
            self.assertEqual(calls,[] if lost else [431])

    def test_real_owned_child_handle_signals_exit_before_rollback_returns(self):
        # No verifier, window, clipboard, desktop switch or input. Exercise
        # Popen's real retained handle to an entirely disposable idle child.
        import subprocess
        child=subprocess.Popen([sys.executable,'-I','-B','-S','-c','import time;time.sleep(10)'],
                               stdin=subprocess.DEVNULL,stdout=subprocess.DEVNULL,
                               stderr=subprocess.DEVNULL,creationflags=subprocess.CREATE_NO_WINDOW)
        try:
            self.assertIsNone(child.poll())
            nb.rollback_child(child)
            self.assertIsNotNone(child.returncode)
            self.assertEqual(child.wait(timeout=0),child.returncode)
        finally:
            if child.poll() is None:
                child.terminate()
                child.wait(timeout=4)

    def test_spawn_rollback_terminates_only_its_exact_live_child_and_waits_before_return(self):
        from unittest.mock import Mock
        for exiting in (True,False):
            child=Mock()
            child.poll.return_value=0 if exiting else None
            nb.rollback_child(child)
            child.poll.assert_called_once_with()
            if exiting: child.terminate.assert_not_called()
            else: child.terminate.assert_called_once_with()
            child.wait.assert_called_once_with(timeout=4)
        nb.rollback_child(None)


class ShellQueueTests(unittest.TestCase):
    def probe(self,rows):
        return nb.warm_shell_observation(50,300,'CoopSoak-owned',rows)

    def test_live_process_alone_is_not_an_initialized_shell(self):
        # Session::start returns as soon as an image-matching Job PID appears.
        self.assertIsNone(self.probe([]))
        self.assertIsNone(self.probe([(1,50,'WorkerW',None,False,None,None,None,None)]))

    def test_only_the_retained_hidden_product_gui_thread_counts(self):
        good=(701,50,'Zed::Window',711,False,50,300,'CoopSoak-owned',True)
        proof=self.probe([good])
        self.assertEqual(proof,dict(hwnd=701,pid=50,tid=711,birth=300,hidden=True,queue=True,same_desktop=True))
        for index,value in [(0,0),(1,51),(3,0),(4,True),(5,51),(6,301),(7,'Default'),(8,False)]:
            row=list(good);row[index]=value
            with self.subTest(index=index),self.assertRaises(RuntimeError): self.probe([row])

if __name__=='__main__':
    unittest.main()
