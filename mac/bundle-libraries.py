import os
import plistlib
import re
import shutil
import subprocess
import sys
from pathlib import Path


def run(*args):
    return subprocess.check_output(args, text=True)


def load_commands(image, architecture=None):
    flags = ("-arch", architecture) if architecture else ()
    output = run("otool", *flags, "-l", str(image))
    return re.split(r"^Load command \d+\s*$", output, flags=re.MULTILINE)


def version_tuple(version):
    if not isinstance(version, str) or not re.fullmatch(r"\d+(?:\.\d+){1,2}", version):
        raise RuntimeError(f"Invalid macOS version: {version!r}")
    return (tuple(map(int, version.split("."))) + (0, 0))[:3]


def deployment_targets(commands):
    for command in commands:
        if re.search(r"^\s*cmd LC_(?:BUILD_VERSION|VERSION_MIN_MACOSX)\s*$", command, re.MULTILINE):
            target = re.search(r"^\s*(?:minos|version) (\S+)\s*$", command, re.MULTILINE)
            if target:
                yield version_tuple(target[1])


def system_library(name):
    return name.startswith(("/usr/lib/", "/System/Library/")) and ".." not in Path(name).parts


def linked_libraries(commands, image):
    for command in commands:
        if not re.search(r"^\s*cmd LC_(?:LOAD(?:_WEAK|_UPWARD)?|REEXPORT|LAZY_LOAD)_DYLIB\s*$", command, re.MULTILINE):
            continue
        match = re.search(r"^\s*name (.+) \(offset \d+\)\s*$", command, re.MULTILINE)
        if not match:
            raise RuntimeError(f"Cannot read a library load path from {image.name}.")
        yield match[1]


def library_search_paths(commands, image):
    for command in commands:
        if not re.search(r"^\s*cmd LC_RPATH\s*$", command, re.MULTILINE):
            continue
        match = re.search(r"^\s*path (.+) \(offset \d+\)\s*$", command, re.MULTILINE)
        if not match:
            raise RuntimeError(f"Cannot read a library search path from {image.name}.")
        yield match[1]


def architecture_slices(image):
    return run("lipo", "-archs", str(image)).split()


def bundle(binary, frameworks, architecture, install_roots=()):
    binary = binary.resolve()
    frameworks = frameworks.resolve()
    if architecture_slices(binary) != [architecture]:
        raise RuntimeError(f"{binary.name} must be built for {architecture} alone.")
    libraries = {}
    targets = set()

    def expand(prefix, original):
        if prefix.startswith("@loader_path/"):
            return original.parent / prefix.removeprefix("@loader_path/")
        if prefix.startswith("@executable_path/"):
            return binary.parent / prefix.removeprefix("@executable_path/")
        return Path(prefix)

    def rewrite(path, original, inherited=()):
        # Inspect the selected slice and resolve its original loader paths.
        commands = load_commands(path, architecture)
        targets.update(deployment_targets(commands))
        original_paths = tuple(dict.fromkeys(library_search_paths(commands, path)))
        local = (expand(prefix, original) for prefix in original_paths)
        rpaths = tuple(dict.fromkeys((*local, *inherited)))
        # Retain search paths for resolving source libraries only. The packaged
        # images use system paths or paths anchored inside the bundle.
        if original_paths:
            delete_paths = [argument for prefix in original_paths for argument in ("-delete_rpath", prefix)]
            run("install_name_tool", *delete_paths, str(path))
        for dependency in linked_libraries(commands, path):
            if system_library(dependency):
                continue
            candidates = ([root / dependency.removeprefix("@rpath/") for root in (*rpaths, *install_roots)]
                          if dependency.startswith("@rpath/") else [expand(dependency, original)])
            source = next((item.resolve() for item in candidates if item.is_absolute() and item.is_file()), None)
            if source is None:
                raise RuntimeError(f"Cannot resolve {dependency} used by {original}")
            name = source.name
            destination = frameworks / name
            if name in libraries and libraries[name] != source:
                raise RuntimeError(f"Library name collision for {name}")
            if name not in libraries:
                libraries[name] = source
                slices = architecture_slices(source)
                if architecture not in slices:
                    raise RuntimeError(f"{source.name} has no {architecture} slice.")
                if len(slices) == 1:
                    shutil.copyfile(source, destination)
                else:
                    run("lipo", str(source), "-thin", architecture, "-output", str(destination))
                os.chmod(destination, 0o755)
                rewrite(destination, source, rpaths)
                run("install_name_tool", "-id", f"@rpath/{name}", str(destination))
                run("codesign", "--force", "--sign", "-", str(destination))
            prefix = "@executable_path/../Frameworks" if path == binary else "@loader_path"
            run("install_name_tool", "-change", dependency, f"{prefix}/{name}", str(path))

    rewrite(binary, binary)
    if not targets:
        raise RuntimeError(f"Cannot determine the deployment target for {binary}")
    major, minor, patch = max(targets)
    return f"{major}.{minor}.{patch}" if patch else f"{major}.{minor}"


def verify(app, architecture):
    contents = app.resolve() / "Contents"
    with (contents / "Info.plist").open("rb") as source:
        info = plistlib.load(source)
    name = info.get("CFBundleExecutable")
    if not isinstance(name, str) or Path(name).name != name or name in ("", ".", ".."):
        raise RuntimeError("Invalid CFBundleExecutable in the macOS bundle.")
    binary = contents / "MacOS" / name
    frameworks = contents / "Frameworks"
    if binary.resolve() != binary or frameworks.resolve() != frameworks:
        raise RuntimeError("The executable or Frameworks directory redirects outside its bundle location.")
    minimum = version_tuple(info.get("LSMinimumSystemVersion"))
    pending = [binary]
    visited = set()
    while pending:
        image = pending.pop()
        if image in visited:
            continue
        visited.add(image)
        if not image.is_file():
            raise RuntimeError(f"Missing bundled image: {image}")
        if architecture_slices(image) != [architecture]:
            raise RuntimeError(f"{image.name} must be packaged for {architecture} alone.")
        commands = load_commands(image, architecture)
        if any(library_search_paths(commands, image)):
            raise RuntimeError(f"Unexpected library search paths in {image.name}.")
        for command in commands:
            if re.search(r"^\s*cmd LC_BUILD_VERSION\s*$", command, re.MULTILINE):
                platform = re.search(r"^\s*platform (\S+)\s*$", command, re.MULTILINE)
                if not platform or platform[1].lower() not in ("1", "macos"):
                    raise RuntimeError(f"{image.name} was built for a platform other than macOS.")
        targets = tuple(deployment_targets(commands))
        if not targets or max(targets) > minimum:
            raise RuntimeError(f"{image.name} requires a newer or unknown macOS version than {info['LSMinimumSystemVersion']}.")
        for dependency in linked_libraries(commands, image):
            if system_library(dependency):
                continue
            if dependency.startswith("@loader_path/"):
                target = image.parent / dependency.removeprefix("@loader_path/")
            elif dependency.startswith("@executable_path/"):
                target = binary.parent / dependency.removeprefix("@executable_path/")
            else:
                raise RuntimeError(f"External library {dependency} referenced by {image.name}.")
            target = target.resolve()
            if not target.is_relative_to(frameworks) or not target.is_file():
                raise RuntimeError(f"Missing or external library {dependency} referenced by {image.name}.")
            pending.append(target)
    print(f"Verified {len(visited)} bundled Mach-O images for {architecture}.")


if __name__ == "__main__":
    if sys.argv[1] == "--verify":
        verify(Path(sys.argv[2]), sys.argv[3])
    else:
        print(bundle(Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3],
                     tuple(Path(root).resolve() for root in sys.argv[4:])))

