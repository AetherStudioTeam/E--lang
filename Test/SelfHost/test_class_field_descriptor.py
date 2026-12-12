"""Dynamic exact-owner and shifted-owner fields retain their ABI semantics."""
from Test.SelfHost.test_native_optimizer import NativeCompilerFixture
from Test.SelfHost import test_language_completion as language_completion
from Test.SelfHost import test_struct_linkage as struct_linkage


SHARED = '''namespace Data;
public class Root{public int64 root;}
public class Left:Root{public int64 left;}
public class Right:Root{public int64 padding;public int64 right;}
public class Combined:Left,Right{public int64 own;}
'''

READERS = '''using Data;
extern "C" int64 ReadRoot(Root item){return item.root;}
extern "C" int64 ReadLeft(Left item){return item.left;}
extern "C" int64 ReadRight(Right item){return item.right;}
extern "C" int64 ReadCombined(Combined item){return item.own;}
'''

BUSINESS = '''using Data;
int32 main(){Combined graph=new Combined();graph.root=17;graph.left=19;
graph.padding=23;graph.right=29;graph.own=31;Right own=new Right();own.root=37;own.right=41;
Root shared=graph;Right secondary=graph;Left primary=graph;
bool good=ReadRoot(shared)==17&&ReadLeft(primary)==19&&ReadRight(secondary)==29&&
ReadCombined(graph)==31&&ReadRight(own)==41&&ReadRoot(own)==37;
delete graph;delete own;return good?0:1;}
'''


class ClassFieldDescriptorTests(NativeCompilerFixture):
    execute_targets = language_completion.LanguageCompletionTests.execute_targets
    invoke = struct_linkage.StructLinkageTests.invoke
    object = struct_linkage.StructLinkageTests.object
    execute_objects = struct_linkage.StructLinkageTests.execute_objects

    def test_unknown_exact_and_shifted_receivers_share_the_same_field_operations(self):
        self.execute_targets(SHARED + READERS + BUSINESS, 'dynamic-field-descriptors')

    def test_distinct_object_descriptor_definitions_survive_source_removal_both_orders(self):
        consumer = '''using Data;
extern "C" int64 ReadRoot(Root item);extern "C" int64 ReadLeft(Left item);
extern "C" int64 ReadRight(Right item);extern "C" int64 ReadCombined(Combined item);
''' + BUSINESS
        for level in range(4):
            library = self.object('field-library', READERS, level, SHARED)
            client = self.object('field-client', consumer, level, SHARED)
            for directory in (library.parent, client.parent):
                for source in directory.glob('*.krt'):
                    source.unlink()
            self.execute_objects(library, client, level)
