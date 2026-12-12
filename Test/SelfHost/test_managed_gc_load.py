"""Bounded request allocation pressure exercises the normal automatic GC policy."""
from Test.SelfHost.test_native_optimizer import NativeCompilerFixture


PROGRAM = r'''using System.GC;using System;
class Request{public Request next;public byte[] body;public int32 tag;}
static int64 finalized;
static int64 invalid;
static int64 peak;
void Finalize(int64 pointer){unsafe(using krt.mem;){Request request=(Request)pointer;
if(request.next.next!=request||request.next.tag!=request.tag+1||
request.body.Length!=262144||request.body[0]!=42||request.body[262143]!=17){invalid++;}
finalized++;}}
Request Build(int32 tag,int32 size){Request first=new Request();Request second=new Request();
first.tag=tag;second.tag=tag+1;first.next=second;second.next=first;
first.body=new byte[size];first.body[0]=42;first.body[size-1]=17;second.body=first.body;return first;}
void Produce(int32 tag){Request request=Build(tag,262144);__krt_register_finalizer((int64)request,Finalize);}
void Exercise(){Request[] active=new Request[8];
for(int32 index=0;index<8;index++){active[index]=Build(index+100,32768);}
for(int32 request=0;request<1024;request++){
Produce(request);Request retained=active[request%8];
int64 live=GC.LiveBytes();if(live>peak){peak=live;}
if(retained.next.next!=retained||retained.tag!=request%8+100||retained.body[0]!=42||retained.body[32767]!=17){invalid++;}}
}
int32 main(){GC.Enable(true);GC.Collect();int64 baseline=GC.LiveObjects();int64 before=GC.CollectionCount();
Exercise();int64 automatic=GC.CollectionCount()-before;
if(automatic<2){return 1;}if(invalid!=0){return 2;}
for(int32 drain=0;drain<4;drain++){GC.Collect();}
if(finalized!=1024){return 3;}if(invalid!=0){return 4;}
if(GC.LiveObjects()!=baseline){return 5;}
if(GC.FinalizerErrors()!=0){return 6;}if(GC.SnapshotFailures()!=0){return 7;}
if(peak>201326592){return 8;}
Console.WriteLine(automatic);Console.WriteLine(peak);Console.WriteLine(finalized);return 0;}
'''


class ManagedGcLoadTests(NativeCompilerFixture):
    def test_automatic_collection_preserves_active_requests_and_drains_finalized_cycles(self):
        for level in (0, 2, 3):
            with self.subTest(optimization=level):
                binary, _ = self.compile(PROGRAM, level)
                result = self.run_process([str(binary)], cwd=self.work, env=self.env,
                                          metadata={"target": "native", "optimization": level,
                                                    "requests": 1024, "payload_bytes_per_request": 262144},
                                          capture_output=True, timeout=90)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                automatic, peak, finalized = map(int, result.stdout.splitlines())
                self.assertGreaterEqual(automatic, 2)
                # The ordinary 64 MiB trigger can retain a batch of finalized
                # objects until the next collection. Three epochs leave room
                # for both batches, the active window and allocation overshoot.
                self.assertLessEqual(peak, 3 * 64 * 1024 * 1024)
                self.assertEqual(finalized, 1024)
