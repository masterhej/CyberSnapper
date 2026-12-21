"""Offline regression tests for the packaged ELF compatibility audit."""
import importlib.util
from pathlib import Path
import tempfile
import shutil
import subprocess
import unittest
from unittest.mock import patch

spec = importlib.util.spec_from_file_location('linux_appimage', Path(__file__).with_name('check-linux-appimage.py'))
checker = importlib.util.module_from_spec(spec)
spec.loader.exec_module(checker)


class ElfAuditTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name) / 'AppDir'
        self.root.mkdir()
        self.executables = self.root / 'usr/bin'
        self.executables.mkdir(parents=True)
        self.report = Path(self.temp.name) / 'elf-audit.json'
        for number in range(11):
            (self.executables / str(number)).write_bytes(b'\x7fELFfixture')
        self.dynamic = ('Dynamic section at offset 0x10\n'
                        ' (NEEDED) Shared library: [libc.so.6]\n'
                        ' (RUNPATH) Library runpath: [$ORIGIN/../lib]')
        self.symbols = ('0000 *UND* (GLIBC_2.35) libc_entry\n'
                        '0000 *UND* (GLIBCXX_3.4.30) std_entry\n'
                        '0000 *UND* (CXXABI_1.3.13) abi_entry')
        self.headers = '  Type: DYN (Position-Independent Executable)\n  INTERP 0x00000040'
        self.libraries = 'libc.so.6 => /lib/x86_64-linux-gnu/libc.so.6 (0x0)'

    def command_output(self, *args, **kwargs):
        if args[0] == 'readelf':
            return self.dynamic if '-d' in args else self.headers
        return {'objdump': self.symbols, 'ldd': self.libraries}[args[0]]

    def audit(self):
        with patch.object(checker, 'output', side_effect=self.command_output):
            return checker.inspect_elf(self.root, self.report)

    def test_baseline_symbols_and_relative_paths(self):
        self.assertEqual(self.audit(), 11)
        self.assertIn('libc.so.6', self.report.read_text())

    def test_too_new_symbol_families(self):
        for family, version in [('GLIBC', '2.36'), ('GLIBCXX', '3.4.31'), ('CXXABI', '1.3.14')]:
            self.symbols = f'0000 *UND* ({family}_{version}) entry'
            with self.subTest(family=family), self.assertRaisesRegex(ValueError, 'symbol limit'):
                self.audit()

    def test_defined_symbols_do_not_raise_required_baseline(self):
        self.symbols = '0000 .text (GLIBC_9.99) locally_defined'
        self.assertEqual(self.audit(), 11)

    def test_static_executables_need_no_dynamic_table(self):
        def static_output(*args, **kwargs):
            self.assertEqual(args[0], 'readelf')
            return 'There is no dynamic section in this file.'
        with patch.object(checker, 'output', side_effect=static_output):
            self.assertEqual(checker.inspect_elf(self.root, self.report), 11)

    def test_missing_library_rejected(self):
        self.libraries = 'libsqlite3.so.0 => not found'
        with self.assertRaisesRegex(ValueError, 'Unresolved dependency'):
            self.audit()

    def test_nonrelocatable_and_empty_rpaths_rejected(self):
        for runtime_path in ('/opt/vendor/lib', '/usr/local/lib', '', '$ORIGIN:', 'relative/lib'):
            self.dynamic = f'Dynamic section at offset 0x10\n (RUNPATH) Library runpath: [{runtime_path}]'
            with self.subTest(path=runtime_path), self.assertRaisesRegex(ValueError, 'runtime path'):
                self.audit()

    def test_origin_traversal_outside_appdir_rejected(self):
        for prefix in ('$ORIGIN', '${ORIGIN}'):
            self.dynamic = f'Dynamic section at offset 0x10\n (RUNPATH) Library runpath: [{prefix}/../../../opt/vendor/lib]'
            with self.subTest(prefix=prefix), self.assertRaisesRegex(ValueError, 'escapes AppDir'):
                self.audit()

    def test_braced_origin_rpath_supported(self):
        self.dynamic = 'Dynamic section at offset 0x10\n (RPATH) Library rpath: [${ORIGIN}/../lib]'
        self.assertEqual(self.audit(), 11)

    def test_dependency_outside_package_system_roots_rejected(self):
        self.libraries = 'libsqlite3.so.0 => /opt/vendor/lib/libsqlite3.so.0 (0x0)'
        with self.assertRaisesRegex(ValueError, 'outside package/system'):
            self.audit()

    def test_bundled_dependency_supported(self):
        library = self.root / 'usr/lib/libsqlite3.so.0'
        library.parent.mkdir(parents=True)
        library.write_bytes(b'fixture library')
        self.libraries = f'libsqlite3.so.0 => {library} (0x0)'
        self.assertEqual(self.audit(), 11)

    def test_apprun_symlink_uses_canonical_origin_and_ldd_path(self):
        target = self.executables / '0'
        alias = self.root / 'AppRun.wrapped'
        alias.symlink_to('usr/bin/0')
        with patch.object(checker, 'output', side_effect=self.command_output) as command:
            self.assertEqual(checker.inspect_elf(self.root, self.report), 12)
        inspected = [call.args[-1] for call in command.call_args_list if call.args[0] == 'ldd']
        self.assertNotIn(str(alias), inspected)
        self.assertEqual(inspected.count(str(target.resolve())), 2)
        self.assertIn('AppRun.wrapped', self.report.read_text())

    def test_symlink_cannot_hide_escape_from_real_elf_location(self):
        target = self.root / 'root-executable'
        target.write_bytes(b'\x7fELFfixture')
        (self.executables / 'alias').symlink_to('../../root-executable')
        # At usr/bin this path looks valid, but the real ELF is at AppDir root.
        with self.assertRaisesRegex(ValueError, 'escapes AppDir'):
            self.audit()

    def test_library_soname_takes_precedence_over_interpreter(self):
        self.dynamic += '\n (SONAME) Library soname: [libexample.so]'
        with patch.object(checker, 'output', side_effect=self.command_output):
            self.assertFalse(checker.is_main_executable(self.executables / '0', self.dynamic))

    def test_dso_alias_preserves_load_path_origin(self):
        self.headers = '  Type: DYN (Shared object file)'
        target = self.executables / '0'
        alias = self.root / 'libalias.so'
        alias.symlink_to('usr/bin/0')
        # Canonical usr/bin/../lib is inside, but DSO alias/../lib is outside.
        with self.assertRaisesRegex(ValueError, 'escapes AppDir'):
            self.audit()
        self.dynamic = 'Dynamic section at offset 0x10\n (NEEDED) [libc.so.6]\n (RUNPATH) [$ORIGIN/child]'
        with patch.object(checker, 'output', side_effect=self.command_output) as command:
            self.assertEqual(checker.inspect_elf(self.root, self.report), 12)
        ldd_paths = [call.args[-1] for call in command.call_args_list if call.args[0] == 'ldd']
        self.assertIn(str(alias), ldd_paths)

    def test_elf_symlink_escape_rejected(self):
        external = Path(self.temp.name) / 'external'
        external.write_bytes(b'\x7fELFexternal')
        (self.root / 'escape').symlink_to(external)
        with self.assertRaisesRegex(ValueError, 'symlink escapes'):
            self.audit()

    def test_implausibly_small_bundle_rejected(self):
        for number in range(1, 11):
            (self.executables / str(number)).unlink()
        with self.assertRaisesRegex(ValueError, 'Unexpectedly few'):
            self.audit()


@unittest.skipUnless(shutil.which('cc') and shutil.which('readelf') and shutil.which('ldd'),
                     'C compiler and ELF tools are required for real loader fixtures')
class RealLoaderOriginTest(unittest.TestCase):
    def test_executable_and_dso_symlinks_have_different_origin_rules(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            for directory in ('usr/bin', 'usr/lib', 'real/child', 'alias/child'):
                (root / directory).mkdir(parents=True)
            leaf = root / 'leaf.c'
            leaf.write_text('int answer(void) { return ANSWER; }\n')
            outer = root / 'outer.c'
            outer.write_text('extern int answer(void); int outer(void) { return answer(); }\n')
            main = root / 'main.c'
            main.write_text('#include <stdio.h>\nextern int answer(void);\nint main(void) { printf("%d", answer()); }\n')
            loader = root / 'loader.c'
            loader.write_text('#include <dlfcn.h>\n#include <stdio.h>\nint main(int c,char**v) { '
                              'void*h=dlopen(v[1],RTLD_NOW); if(!h) return 1; '
                              'int(*f)(void)=dlsym(h,"outer"); printf("%d",f()); }\n')
            def compile(*args):
                subprocess.run(['cc', *map(str, args)], check=True, capture_output=True, timeout=30)
            for destination, answer in (('usr/lib', '42'), ('real/child', '42'), ('alias/child', '99')):
                compile('-shared', '-fPIC', '-DANSWER=' + answer, leaf, '-o', root / destination / 'libleaf.so')
            executable = root / 'usr/bin/app'
            compile(main, '-L' + str(root / 'usr/lib'), '-lleaf', '-Wl,-rpath,$ORIGIN/../lib', '-o', executable)
            app_alias = root / 'AppRun.wrapped'
            app_alias.symlink_to('usr/bin/app')
            self.assertEqual(subprocess.check_output([str(app_alias)], text=True), '42')
            dynamic = checker.output('readelf', '-d', str(executable))
            self.assertTrue(checker.is_main_executable(executable, dynamic))
            dso = root / 'real/libouter.so'
            compile('-shared', '-fPIC', outer, '-L' + str(root / 'real/child'), '-lleaf',
                    '-Wl,-rpath,$ORIGIN/child', '-o', dso)
            compile(loader, '-ldl', '-o', root / 'loader')
            dso_alias = root / 'alias/libouter.so'
            dso_alias.symlink_to('../real/libouter.so')
            self.assertEqual(subprocess.check_output([str(root / 'loader'), str(dso)], text=True), '42')
            self.assertEqual(subprocess.check_output([str(root / 'loader'), str(dso_alias)], text=True), '99')
            self.assertFalse(checker.is_main_executable(dso, checker.output('readelf', '-d', str(dso))))


if __name__ == '__main__':
    unittest.main()
