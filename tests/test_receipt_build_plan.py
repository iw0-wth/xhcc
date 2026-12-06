"""Host compatibility contracts and bounded plans; no module execution."""
from pathlib import Path
import importlib.util
import unittest
ROOT=Path(__file__).resolve().parents[1]
spec=importlib.util.spec_from_file_location('receipt_plan',ROOT/'tools/prepare_receipt_build.py')
p=importlib.util.module_from_spec(spec); spec.loader.exec_module(p)

class ReceiptBuildPlan(unittest.TestCase):
    def key(self, argv=None, **changes):
        values=dict(module_sha256='a'*64,package_content_sha256='b'*64,
                    target_abi='arm-none-eabi/cortex-m0',tool='arm-none-eabi-gcc',
                    logical_source_cwd='/sd/project/ports/minimal',source_identity='../../py/compile.c',
                    argv=argv or ['arm-none-eabi-gcc','-c','../../py/compile.c','-I../../','-Os','-mcpu=cortex-m0','-MMD','-o','a.o','-MF','a.P'])
        values.update(changes); return p.contract(**values)[0]

    def test_generation_and_observation_do_not_change_codegen_contract(self):
        a=['arm-none-eabi-gcc','-c','a.c','-MMD','-o','/work/A/a.o','-MF','/work/A/a.P']
        b=['arm-none-eabi-gcc','-c','a.c','-MMD','-o','/work/B/a.o','-MF','/work/B/a.P',
           '--build-receipt','/work/B/a.receipt','--receipt-contract','c'*64,'--memory-report']
        self.assertEqual(self.key(a),self.key(b))
        for argv in (['-o'],['-MF'],['--build-receipt']):
            with self.assertRaises(ValueError): p.effective_argv(argv)

    def test_real_compatibility_changes_invalidate(self):
        original=self.key()
        for changes in ({'module_sha256':'c'*64},{'package_content_sha256':'c'*64},
                        {'target_abi':'riscv32'},{'tool':'different-gcc'},
                        {'logical_source_cwd':'/different'},{'source_identity':'b.c'},
                        {'package_root':'/different'}, {'argv':['-c','a.c','-O2']},
                        {'argv':['-c','a.c','-Iother']},{'argv':['-c','a.c','-DCHANGE=1']}):
            self.assertNotEqual(original,self.key(**changes))

    def test_order_and_mixed_original_receipt_paths(self):
        rows=[('/work/C/a.o','a'*64,'/work/A/a.receipt'),('/work/C/b.o','b'*64,'/work/B/b.receipt')]
        text=p.reuse_plan(rows)
        self.assertEqual(text,'XHREUSE1\n'+''.join('\t'.join(r)+'\n' for r in rows))
        self.assertFalse((ROOT/'work/C/a.o').exists())

    def test_plan_rejects_duplicates_unsafe_paths_and_bounds(self):
        row=('new.o','a'*64,'missing.receipt')
        for rows in ([row,row],[('space target','a'*64,'old')],[('new','X'*64,'old')],
                     [('new','a'*64,'x'*512)],[('new%pattern','a'*64,'old')],
                     [('new','a'*64,'old\x7f')],[(str(i),'a'*64,'old') for i in range(513)],
                     [('x'*480+str(i),'a'*64,'y'*480) for i in range(300)]):
            with self.assertRaises(ValueError): p.reuse_plan(rows)
        self.assertEqual(p.reuse_plan([]),'XHREUSE1\n')

if __name__=='__main__': unittest.main()
