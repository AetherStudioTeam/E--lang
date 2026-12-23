"""Exercise general recursion and value numbering through actual native/VM code."""
import shutil
import signal
import subprocess

from Test.SelfHost.test_native_optimizer import NativeCompilerFixture
from Test.SelfHost import test_language_completion as language_completion
from Test.SelfHost import test_module_abi as module_abi


class RecursiveOptimizerTests(NativeCompilerFixture):
    execute_targets = language_completion.LanguageCompletionTests.execute_targets
    invoke = module_abi.ModuleAbiTests.invoke
    object = module_abi.ModuleAbiTests.object
    execute_objects = module_abi.ModuleAbiTests.execute_objects

    def test_binary_recursion_preserves_distinct_parameters_and_fresh_locals(self):
        def reference(depth, first, second):
            if depth <= 0:
                return first * 100 + second
            return reference(depth - 1, second, first + 3) + reference(depth - 2, first + 2, second + 5)
        expected = reference(8, 7, 11)
        self.execute_targets('''
int64 Fold(int32 depth,int64 first,int64 second){
int64 fresh;if(depth<=0){return fresh+first*100+second;}
return Fold(depth-1,second,first+3)+Fold(depth-2,first+2,second+5);}
int32 main(){return Fold(8,7,11)==EXPECTED?0:1;}
'''.replace('EXPECTED', str(expected)), 'recursive-distinct-frames')

    def test_narrow_return_conversions_are_preserved_before_tail_returns(self):
        self.execute_targets('''
int32 Narrow(int32 depth){if(depth==0){return 40000;}return (int16)Narrow(depth-1);}
int32 Mask(int32 depth){if(depth==0){return 1000;}return (uint8)Mask(depth-1);}
int32 Mixed(int32 depth){if(depth<=0){return 40000;}return (int16)Mixed(depth-1)+Mixed(depth-2);}
int32 main(){if(Narrow(9)!=-25536||Mask(9)!=232||Mixed(5)!=-4288){return 1;}return 0;}
''', 'recursive-result-conversions')

    def test_associative_returns_preserve_integer_precision_and_parameter_cycles(self):
        self.execute_targets('''
int30 Sum(int32 depth,int30 value){if(depth==0){return value;}return (int30)(value+Sum(depth-1,value));}
uint8 Product(int32 depth){if(depth==0){return 1;}return (uint8)(3*Product(depth-1));}
int64 Rotate(int32 depth,int64 first,int64 second,int64 third){
if(depth==0){return first*100+second*10+third;}return depth+Rotate(depth-1,second,third,first);}
int64 Bits(int32 depth,int64 value){if(depth==0){return value;}return value^Bits(depth-1,value+3);}
int32 main(){if(Sum(8,(int30)536870911)!=536870903||Product(8)!=161){return 1;}
if(Rotate(5,1,2,3)!=327||Bits(3,7)!=16){return 2;}return 0;}
''', 'recursive-associative-widths')

    def test_associative_tail_returns_execute_large_inputs_without_new_frames(self):
        source = '''
int64 Total(int32 depth,int64 value){if(depth==0){return value;}return value+Total(depth-1,value);}
uint8 Product(int32 depth){if(depth==0){return 1;}return (uint8)(3*Product(depth-1));}
int32 main(){return Total(300000,7)==2100007&&Product(300000)==129?0:1;}
'''
        self.execute(source, levels=(2, 3))

    def test_nonassociative_float_mutual_and_unrelated_calls_keep_their_order(self):
        self.execute_targets('''
int32 Difference(int32 depth){if(depth==0){return 7;}return depth-Difference(depth-1);}
float64 Fraction(int32 depth){if(depth==0){return 1.0;}return Fraction(depth-1)+(depth%2==0?10000000000000000.0:-10000000000000000.0);}
extern int32 Odd(int32 depth);int32 Even(int32 depth){if(depth==0){return 1;}return Odd(depth-1);}
int32 Odd(int32 depth){if(depth==0){return 0;}return Even(depth-1);}
int32 Leaf(int32 value){return value*3+1;}
int32 Other(int32 depth){if(depth==0){return 2;}return Leaf(depth)+Other(depth-1);}
int32 main(){if(Difference(5)!=-4||Fraction(2)!=0.0){return 1;}
if(Even(18)!=1||Odd(18)!=0||Other(4)!=36){return 2;}return 0;}
''', 'recursive-ordered-operations')

    def test_recursive_effects_ref_aliases_and_exception_cleanup_remain_observable(self):
        self.execute_targets('''
static int32 events;static int32 cleaned;
int32 Observe(int32 depth){events=events*10+depth;if(depth<=1){return 1;}
return Observe(depth-1)+Observe(depth-2);}
int32 Cleanup(int32 depth){try{if(depth==0){throw 7;}return depth+Cleanup(depth-1);}finally{cleaned++;}}
int32 Borrow(int32 depth,ref int32 previous){int32 local=depth+100;if(depth==0){return previous;}return depth+Borrow(depth-1,ref local);}
int32 Touch(int32 value){events++;return value;}
int32 main(){int32 value=0;events=0;
if(Touch(3)+Touch(3)!=6||events!=2){return 1;}
events=0;if(Observe(3)!=3||events!=32101){return 2;}
try{Cleanup(4);}catch(int32 result){if(result!=7){return 3;}}
if(cleaned!=5||Borrow(4,ref value)!=111){return 4;}return 0;}
''', 'recursive-observable-effects')

    def test_pure_call_reuse_keeps_first_trapping_execution(self):
        self.execute('''
int32 Divide(int32 divisor){return 17/divisor;}
int32 main(){return Divide(0)+Divide(0);}
''', expected=-signal.SIGFPE)

    def test_affine_reuse_preserves_narrowing_before_widening_and_signed_wrap(self):
        self.execute_targets('''
int64 Evaluate(int64 value){return value*3+1;}
int32 Repeat(int32 depth,int32 value){if(depth==0){return value;}return Repeat(depth-1,value)+Repeat(depth-1,value);}
int32 main(){int64 value=2147483647;int32 small=1000;
if(Evaluate((int32)(value+1)+1)!=-6442450940||Evaluate(value+2)!=6442450948){return 1;}
if(Evaluate((int8)(small-1)-1)!=-77||Evaluate(small-2)!=2995){return 2;}
if(Repeat(5,(int32)2147483647)!=-32){return 3;}return 0;}
''', 'affine-projection-boundaries')

    def test_metadata_templates_keep_original_source_lines_after_optimization(self):
        readelf = shutil.which('readelf')
        if readelf is None:
            self.skipTest('readelf is required')
        provider_source = '''namespace RecursiveLibrary;
public T Select<T>(int32 depth,T value){
    if(depth==0){return value;}
    return Select<T>(depth-1,value);
}
'''
        provider = self.object('recursive-provenance-provider', provider_source, 3)
        for path in self.work.rglob('*.krt'):
            path.unlink()
        consumer = self.work / 'recursive-provenance-consumer.krt'
        consumer.write_text('using RecursiveLibrary;int32 main(){return Select<int32>(3,42)-42;}')
        output = self.work / 'recursive-provenance-program'
        result = self.invoke(consumer, provider, '--debug', '-O3', '-o', output)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        result = subprocess.run([str(output)], cwd=self.work, env=self.env, capture_output=True, timeout=15)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        decoded = subprocess.run([readelf, '--wide', '--debug-dump=decodedline', str(output)],
                                 capture_output=True, text=True, timeout=15)
        self.assertEqual(decoded.returncode, 0, decoded.stderr)
        self.assertIn('recursive-provenance-provider', decoded.stdout)
        rows = [line.split() for line in decoded.stdout.splitlines()
                if 'recursive-provenance-provider' in line and '0x' in line]
        self.assertTrue(any(len(row) > 1 and row[1] in ('3', '4') for row in rows), decoded.stdout)


if __name__ == '__main__':
    import unittest
    unittest.main()
