"""Check allocation provenance against inheritance, aliases and header effects."""
import re
import signal

from Test.SelfHost.test_native_optimizer import NativeCompilerFixture
from Test.SelfHost import test_native_ssa as native_ssa
from Test.SelfHost import test_language_completion as language_completion


class ClassFieldOptimizerTests(NativeCompilerFixture):
    ir = native_ssa.NativeSsaTests.ir
    execute_targets = language_completion.LanguageCompletionTests.execute_targets

    def test_fresh_object_loop_retains_header_reads_and_folds_owner_searches(self):
        source = '''class Counter{public int64 count;public int64 value;}
int32 main(){Counter item=new Counter();Counter alias=item;int32 index=0;
while(index<3000){alias.count++;item.value+=index&7;index++;}
bool correct=item.count==3000&&alias.value==10500;delete item;return correct?0:1;}
'''
        self.execute_targets(source, 'fresh-class-loop')
        for level in (2, 3):
            graph = self.ir(source, level).split('function 1 {', 1)[0]
            self.assertNotIn('class.field.address', graph)
            self.assertRegex(graph, r'= load %\d+')
            self.assertRegex(graph, r'= address %\d+')

        # Compare the same eligible functions with and without preceding
        # oversized, handler and foreign functions. Runtime results and IR
        # together keep the global effort limit and its safe fallback visible.
        def function(name, branches, offset=0, *, foreign=False, handler=False):
            updates = ''.join(f'if(input=={i}){{item.value+={i};}}' for i in range(branches))
            body = f'item.value=input+{offset};{updates}return (int32)item.value;'
            if handler:
                body = 'try{' + body + '}finally{delete item;}'
            else:
                body = body.replace('return (int32)item.value;',
                                    'int32 result=(int32)item.value;delete item;return result;')
            return ('extern "C" ' if foreign else '') + f'int32 {name}(int32 input)' + '{Counter item=new Counter();' + body + '}\n'

        count = 24
        declarations = ''.join(function(f'Budget{i}', 40, i) for i in range(count))
        prefix = (function('Oversized', 200) + function('Handled', 40, handler=True) +
                  function('Foreign', 40, foreign=True))
        expected = sum(34 + i for i in range(count))
        calls = '+'.join(f'Budget{i}(17)' for i in range(count))
        variants = (
            ('budget-eligible', '', '', 0),
            ('budget-ineligible-prefix', prefix,
             'if(Oversized(17)!=34||Handled(17)!=34||Foreign(17)!=34){return 2;}', 3),
        )
        observations = {}
        for name, before, checks, start in variants:
            program = ('class Counter{public int64 value;}\n' + before + declarations +
                       'int32 BudgetEnd(int32 input){return input;}\n' +
                       f'int32 main(){{{checks}return {calls}=={expected}?0:1;}}\n')
            self.execute_targets(program, name)
            for level in (2, 3):
                graph = self.ir(program, level)
                functions = re.findall(r'function (\d+) \{\n(.*?)\n\}', graph, re.S)
                self.assertGreaterEqual(len(functions), start + count + 2, graph)
                first_values = []
                for _, body in functions[:start + count + 1]:
                    entry = re.search(r'%(\d+):i\d+ = parameter 0\b', body)
                    self.assertIsNotNone(entry, body)
                    first_values.append(int(entry.group(1)))
                costs = []
                folded = []
                for index in range(start, start + count):
                    body = functions[index][1]
                    blocks = len(re.findall(r'^bb\d+:$', body, re.M))
                    # ID differences include omitted SSA holes and effect
                    # instructions, which counting visible definitions misses.
                    cost = blocks * (first_values[index + 1] - first_values[index])
                    costs.append(cost)
                    folded.append('class.field.address' not in body)
                self.assertTrue(all(0 < cost < 1048576 for cost in costs), costs)
                self.assertGreater(sum(costs), 1048576, costs)
                self.assertTrue(any(folded), folded)
                self.assertTrue(any(not value for value in folded), folded)
                self.assertLessEqual(sum(cost for cost, yes in zip(costs, folded) if yes), 1048576)
                if start:
                    large = functions[0][1]
                    large_cost = len(re.findall(r'^bb\d+:$', large, re.M)) * (first_values[1] - first_values[0])
                    self.assertGreater(large_cost, 1048576, large_cost)
                    for _, body in functions[:start]:
                        self.assertIn('class.field.address', body)
                    self.assertEqual(folded, observations[level])
                else:
                    observations[level] = folded

    def test_known_secondary_owner_layout_handles_wide_struct_fields(self):
        self.execute_targets('''struct Row{int64 id;uint128 amount;byte key[5];}
class Left{public int64 first;}class Right{public Row row;public int64 second;}
class Combined:Left,Right{public int64 own;}
int32 main(){Combined value=new Combined();Right alias=value;
value.first=17;value.second=19;value.own=23;Row row=default(Row);
row.id=29;row.amount=((uint128)1<<100)+31;row.key[4]=37;alias.row=row;
int32 index=0;while(index<40){value.first++;alias.second+=2;index++;}
Row result=value.row;bool correct=value.first==57&&value.second==99&&value.own==23&&
result.id==29&&result.amount==row.amount&&result.key[4]==37;
delete value;return correct?0:1;}
''', 'known-secondary-wide-row')

    def test_unknown_receiver_keeps_dynamic_owner_lookup(self):
        source = '''class Left{public int64 first;}class Right{public int64 padding;public int64 second;}
class Combined:Left,Right{}
int64 Read(Right value){return value.second;}
int32 main(){Combined value=new Combined();value.padding=17;value.second=29;
Right direct=new Right();direct.second=37;
bool correct=Read(value)==29&&Read(direct)==37;delete value;delete direct;return correct?0:1;}
'''
        self.execute_targets(source, 'unknown-secondary-receiver')
        for level in (2, 3):
            graph = self.ir(source, level).split('function 1 {', 1)[0]
            self.assertIn('class.field.address', graph)

    def test_header_write_direct_and_transitive_invalidates_descriptor_facts(self):
        self.execute_targets('''class Left{public int64 first;}
class Right{public int64 padding;public int64 second;}class Combined:Left,Right{}
void ReplaceHeader(Right value,Right replacement){unsafe(using krt.mem;){
((int64*)(int64)value)[0]=((int64*)(int64)replacement)[0];}}
int32 main(){Combined value=new Combined();Right alias=value;Right replacement=new Right();
value.first=17;value.padding=29;value.second=41;replacement.second=53;
int64 original;unsafe(using krt.mem;){original=((int64*)(int64)value)[0];}
ReplaceHeader(alias,replacement);if(alias.second!=29){return 1;}
unsafe(using krt.mem;){((int64*)(int64)value)[0]=original;}
if(alias.second!=41){return 2;}
unsafe(using krt.mem;){((int64*)(int64)value)[0]=((int64*)(int64)replacement)[0];}
if(alias.second!=29){return 3;}
unsafe(using krt.mem;){((int64*)(int64)value)[0]=original;}
delete replacement;delete value;return 0;}
''', 'unsafe-object-header-effects')

    def test_unproven_null_object_access_keeps_its_trap(self):
        source = '''class Counter{public int64 value;}
int32 main(){unsafe(using krt.mem;){Counter value=(Counter)0;return (int32)value.value;}}
'''
        self.execute(source, expected=-signal.SIGSEGV)
        for level in (2, 3):
            self.assertIn('class.field.address', self.ir(source, level))

    def test_repeated_checks_keep_only_first_read_on_each_reachable_path(self):
        source = '''class Counter{public int64 first;public int64 second;}
int32 main(){Counter value=new Counter();int32 index=0;
while(index<200){value.first++;value.second+=3;index++;}
bool correct=value.first==200&&value.second==600;delete value;return correct?0:1;}
'''
        self.execute_targets(source, 'class-header-check-reuse')
        for level in (2, 3):
            graph = self.ir(source, level).split('function 1 {', 1)[0]
            allocation = int(re.search(r'%(\d+):i64 = call \d+ ', graph).group(1))
            aliases = {allocation}
            for value, incoming in re.findall(r'%(\d+):i64 = cast -?8 %(\d+)', graph):
                if int(incoming) in aliases:
                    aliases.add(int(value))
            header_reads = [int(incoming) for incoming in re.findall(r'= load %(\d+)', graph)
                            if int(incoming) in aliases]
            # One check protects the loop body; a possible zero-iteration exit
            # retains its own first check before observing the final fields.
            self.assertEqual(len(header_reads), 2, graph)

    def test_failed_fresh_allocation_preserves_trap_and_zero_iteration_behavior(self):
        limit = '''class Large{public byte bytes[10485760];public int64 value;}
int32 main(){int32 count=(int32)syscall(39,0,0,0,0,0,0);count=count-count;
unsafe(using krt.mem;){uint64 limit[2];limit[0]=1048576;limit[1]=1048576;
if(syscall(160,9,(int64)&limit[0],0,0,0,0)!=0){return 7;}}
Large value=new Large();BODY}
'''
        self.execute(limit.replace('BODY', 'return (int32)value.value;'), expected=-signal.SIGSEGV)
        self.execute(limit.replace('BODY', 'while(count>0){count+=(int32)value.value;count--;}return 0;'))

    def test_foreign_definition_keeps_every_call_and_recursive_boundary(self):
        source = '''extern "C" int32 Twice(int32 value){return value+value;}
extern "C" int32 Total(int32 depth){if(depth==0){return 1;}return depth+Total(depth-1);}
extern "C" int32 Tree(int32 depth){if(depth<2){return 1;}return Tree(depth-1)+Tree(depth-2);}
int32 main(){return Twice(7)+Twice(7)==28&&Total(5)==16&&Tree(8)==34?0:1;}
'''
        self.execute(source)
        for level in (2, 3):
            graph = self.ir(source, level)
            user_graph = graph.split('function 4 {', 1)[0]
            self.assertEqual(len(re.findall(r'= call 0\b', user_graph)), 2)
            total = user_graph.split('function 1 {', 1)[1].split('function 2 {', 1)[0]
            tree = user_graph.split('function 2 {', 1)[1].split('function 3 {', 1)[0]
            self.assertEqual(len(re.findall(r'= call 1\b', total)), 1)
            self.assertEqual(len(re.findall(r'= call 2\b', tree)), 2)
