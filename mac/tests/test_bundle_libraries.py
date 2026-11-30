import contextlib
import importlib.util
import io
import plistlib
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch


SCRIPT = Path(__file__).resolve().parents[1] / "bundle-libraries.py"
spec = importlib.util.spec_from_file_location("bundle_libraries", SCRIPT)
bundler = importlib.util.module_from_spec(spec)
spec.loader.exec_module(bundler)


def load_library(path, command="LC_LOAD_DYLIB"):
    return f"cmd {command}\n         name {path} (offset 24)"


def load_version(version="13.0", platform="MACOS"):
    return f"cmd LC_BUILD_VERSION\n      cmdsize 32\n     platform {platform}\n        minos {version}\n          sdk 15.0"


class BundleVerification(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.app = Path(scratch.name).resolve() / "DB Cowboy.app"
        contents = self.app / "Contents"
        frameworks = contents / "Frameworks"
        frameworks.mkdir(parents=True)
        (contents / "MacOS").mkdir()
        with (contents / "Info.plist").open("wb") as target:
            plistlib.dump({"CFBundleExecutable": "DbCowboy", "LSMinimumSystemVersion": "13.0"}, target)
        self.images = {
            contents / "MacOS" / "DbCowboy": [load_version(),
                load_library("/System/Library/Frameworks/AppKit.framework/Versions/C/AppKit"),
                load_library("@executable_path/../Frameworks/libpq.5.dylib")],
            frameworks / "libpq.5.dylib": [load_version(platform="1"),
                load_library("@rpath/libpq.5.dylib", "LC_ID_DYLIB"),
                load_library("@loader_path/libssl.3.dylib", "LC_REEXPORT_DYLIB")],
            frameworks / "libssl.3.dylib": [load_version(),
                load_library("/usr/lib/libSystem.B.dylib", "LC_LOAD_WEAK_DYLIB"),
                load_library("@loader_path/libpq.5.dylib")],
        }
        self.executable, self.pq, self.ssl = self.images
        for image in self.images:
            image.touch()
        self.checked = []
        self.architectures = {}
        patcher = patch.object(bundler, "run", side_effect=self.run_tool)
        patcher.start()
        self.addCleanup(patcher.stop)

    def run_tool(self, *args):
        image = Path(args[-1])
        if args[:-1] == ("lipo", "-archs"):
            self.checked.append(image)
            return self.architectures.get(image, "arm64")
        self.assertEqual(args[:-1], ("otool", "-arch", "arm64", "-l"))
        return f"{image}:\n" + "\n".join(f"Load command {index}\n            {command}"
                                           for index, command in enumerate(self.images[image]))

    def test_checks_transitive_libraries_without_looping(self):
        stdout = io.StringIO()
        with contextlib.redirect_stdout(stdout):
            bundler.verify(self.app, "arm64")
        self.assertCountEqual(self.checked, self.images)
        self.assertIn("Verified 3 bundled Mach-O images", stdout.getvalue())

    def test_rejects_dependencies_supplied_by_the_runner(self):
        for dependency in ("/opt/homebrew/lib/libcrypto.dylib", "@rpath/libcrypto.dylib"):
            with self.subTest(dependency=dependency):
                self.images[self.ssl][-1] = load_library(dependency)
                with self.assertRaisesRegex(RuntimeError, "External library"):
                    bundler.verify(self.app, "arm64")

    def test_rejects_leftover_search_paths_on_transitive_libraries(self):
        self.images[self.ssl].append("cmd LC_RPATH\n path /opt/homebrew/lib (offset 12)")
        with self.assertRaisesRegex(RuntimeError, "Unexpected library search paths in libssl.3.dylib"):
            bundler.verify(self.app, "arm64")

    def test_rejects_missing_and_out_of_bundle_paths(self):
        for dependency in ("@loader_path/absent.dylib", "@loader_path/../../outside.dylib"):
            with self.subTest(dependency=dependency):
                self.images[self.ssl][-1] = load_library(dependency)
                with self.assertRaisesRegex(RuntimeError, "Missing or external library"):
                    bundler.verify(self.app, "arm64")

    def test_requires_the_requested_architecture_on_every_image(self):
        for slices in ("x86_64", "arm64 x86_64"):
            with self.subTest(slices=slices):
                self.architectures[self.ssl] = slices
                with self.assertRaisesRegex(RuntimeError, "libssl.3.dylib must be packaged for arm64 alone"):
                    bundler.verify(self.app, "arm64")

    def test_rejects_newer_or_non_macos_library(self):
        for version in (load_version("14.1"), load_version(platform="IOS")):
            with self.subTest(version=version):
                self.images[self.ssl][0] = version
                with self.assertRaisesRegex(RuntimeError, "newer|other than macOS"):
                    bundler.verify(self.app, "arm64")


class BundleCreation(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        root = Path(scratch.name).resolve()
        self.source = root / "homebrew lib"
        self.frameworks = root / "Frameworks"
        self.source.mkdir()
        self.frameworks.mkdir()
        self.executable = root / "DbCowboy"
        self.driver = self.source / "libdriver.dylib"
        self.crypto = self.source / "libcrypto.dylib"
        self.images = {
            self.executable: [load_version(), f"cmd LC_RPATH\n path {self.source} (offset 12)",
                              load_library("@rpath/libdriver.dylib")],
            self.driver: [load_version("14.0"), load_library("@rpath/libdriver.dylib", "LC_ID_DYLIB"),
                          load_library("@rpath/libcrypto.dylib", "LC_LOAD_UPWARD_DYLIB")],
            self.crypto: [load_version(), load_library("/usr/lib/libSystem.B.dylib", "LC_LOAD_WEAK_DYLIB")],
        }
        for image in self.images:
            image.write_bytes(b"fake Mach-O")
        self.architectures = {self.executable: "arm64", self.driver: "x86_64 arm64", self.crypto: "arm64"}
        self.calls = []
        patcher = patch.object(bundler, "run", side_effect=self.run_tool)
        patcher.start()
        self.addCleanup(patcher.stop)

    def run_tool(self, *args):
        self.calls.append(args)
        if args[:2] == ("lipo", "-archs"):
            return self.architectures[Path(args[-1])]
        if args[0] == "lipo":
            self.assertEqual(args[1:-1], (str(self.driver), "-thin", "arm64", "-output"))
            Path(args[-1]).write_bytes(b"arm64 slice")
            return ""
        if args[0] == "otool":
            self.assertEqual(args[:4], ("otool", "-arch", "arm64", "-l"))
            image = Path(args[-1])
            if image != self.executable:
                self.assertEqual(image.parent, self.frameworks)
                image = self.source / image.name
            return "\n".join(f"Load command {index}\n {command}"
                             for index, command in enumerate(self.images[image]))
        self.assertIn(args[0], ("install_name_tool", "codesign"))
        return ""

    def test_thins_universal_library_and_reads_only_requested_load_commands(self):
        driver = self.frameworks / self.driver.name
        crypto = self.frameworks / self.crypto.name
        self.assertEqual(bundler.bundle(self.executable, self.frameworks, "arm64"), "14.0")
        self.assertEqual(driver.read_bytes(), b"arm64 slice")
        self.assertEqual(crypto.read_bytes(), self.crypto.read_bytes())
        self.assertIn(("install_name_tool", "-delete_rpath", str(self.source), str(self.executable)), self.calls)
        self.assertIn(("install_name_tool", "-change", "@rpath/libcrypto.dylib",
                       "@loader_path/libcrypto.dylib", str(driver)), self.calls)
        self.assertIn(("install_name_tool", "-change", "@rpath/libdriver.dylib",
                       "@executable_path/../Frameworks/libdriver.dylib", str(self.executable)), self.calls)
        self.assertIn(("codesign", "--force", "--sign", "-", str(driver)), self.calls)

    def test_rejects_dependencies_without_requested_slice(self):
        self.architectures[self.driver] = "x86_64"
        with self.assertRaisesRegex(RuntimeError, "libdriver.dylib has no arm64 slice"):
            bundler.bundle(self.executable, self.frameworks, "arm64")
