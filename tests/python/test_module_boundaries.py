"""Structural checks for the module boundaries M7 promised to keep.

These are not style rules. They guard the dependency direction that lets the
daemon use artifact verification without a window server and keeps WebKit out
of every target that does not need it.
"""

import pathlib
import re
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
SOURCE_SUFFIXES = {".h", ".hpp", ".hh", ".cpp", ".cc", ".mm", ".m"}
MODULES = ROOT / "modules"
ASSISTANT = ROOT / "assistant"
CMAKE = ASSISTANT / "CMakeLists.txt"
ARTIFACTS_CMAKE = MODULES / "artifacts" / "CMakeLists.txt"


def sources(*roots):
    for base in roots:
        for path in sorted(base.rglob("*")):
            if path.suffix in SOURCE_SUFFIXES and path.is_file():
                yield path


def read(path):
    return path.read_text(encoding="utf-8", errors="replace")


def target_section(text, target):
    """Returns the declaration plus its following link lines.

    The section runs from `add_library(target` (or `add_executable`) to the
    next target declaration, so it includes target_link_libraries and any
    surrounding `if(APPLE)` guard.
    """
    declaration = re.search(
        r"add_(?:library|executable)\({}\b".format(re.escape(target)), text)
    if declaration is None:
        raise AssertionError("{} is not declared".format(target))
    start = declaration.start()
    following = re.search(
        r"\n[ \t]*(?:add_library|add_executable)\(", text[declaration.end():])
    end = (declaration.end() + following.start()
           if following is not None else len(text))
    return text[start:end]


class DependencyDirectionTest(unittest.TestCase):
    def test_modules_do_not_include_assistant_or_frontend_code(self):
        pattern = re.compile(
            r'^\s*#\s*(?:include|import)\s*[<"]'
            r'(?:assistant|frontend|hologram|engine)/', re.MULTILINE)
        offenders = []
        for path in sources(MODULES):
            if pattern.search(read(path)):
                offenders.append(path.relative_to(ROOT).as_posix())
        self.assertEqual(offenders, [],
                         "modules must not depend on the app or renderer")

    def test_modules_do_not_import_webkit_or_cocoa(self):
        pattern = re.compile(
            r'^\s*#\s*(?:include|import)\s*[<"](?:WebKit|Cocoa)/',
            re.MULTILINE)
        offenders = []
        for path in sources(MODULES):
            if pattern.search(read(path)):
                offenders.append(path.relative_to(ROOT).as_posix())
        self.assertEqual(offenders, [], "modules must stay headless")

    def test_artifacts_module_stays_platform_neutral(self):
        cmake = read(ARTIFACTS_CMAKE)
        block = target_section(cmake, "klina_artifacts")
        self.assertNotIn("WebKit", block)
        self.assertNotIn("hologram", block)
        self.assertNotIn("engine", block)
        self.assertNotRegex(block, r"assistant_ui|klina_display")
        self.assertIn("klina_common", block)


class WebKitConfinementTest(unittest.TestCase):
    def test_webkit_implementation_lives_only_in_the_web_backend(self):
        # Comments elsewhere may name WKWebView; actual framework use is what
        # matters. Only the Objective-C++ backend may import or subclass it.
        pattern = re.compile(
            r'#\s*import\s*<WebKit/|WKWebViewConfiguration|'
            r'WKUserContentController|@interface\s+Klina')
        found = set()
        for path in sources(ASSISTANT):
            if pattern.search(read(path)):
                found.add(path.relative_to(ROOT).as_posix())
        self.assertEqual(
            found, {"assistant/frontend/display/WebDisplayBackend.mm"})

    def test_display_core_has_no_webkit_dependency(self):
        block = target_section(read(CMAKE), "klina_display")
        self.assertNotIn("WebDisplayBackend", block)
        self.assertNotIn("WebKit", block)
        self.assertIn("DisplayHost.cpp", block)

    def test_web_backend_is_a_separate_optional_library(self):
        text = read(CMAKE)
        block = target_section(text, "klina_display_web")
        self.assertIn("WebDisplayBackend.mm", block)
        self.assertIn("${WEBKIT_FRAMEWORK}", block)
        self.assertIn("PUBLIC klina_display", block)

    def test_ui_reaches_webkit_only_through_private_apple_link(self):
        text = read(CMAKE)
        ui = target_section(text, "assistant_ui")
        self.assertIn("klina_display", ui)
        self.assertNotIn("WebDisplayBackend.mm", ui)
        # The web backend is linked privately, so it is not part of the UI's
        # public interface and cannot leak into non-Apple targets.
        self.assertRegex(
            text,
            r"if\(APPLE\)\s*target_link_libraries\(assistant_ui PRIVATE\s+"
            r"klina_display_web\)\s*endif\(\)")


class SingleDisplayOwnerTest(unittest.TestCase):
    def test_there_is_one_display_host_and_no_parallel_manager(self):
        definitions = []
        parallel = []
        for path in sources(ASSISTANT, MODULES):
            text = read(path)
            if re.search(r"\bclass\s+DisplayHost\b", text):
                definitions.append(path.relative_to(ROOT).as_posix())
            if re.search(r"\b(?:class|struct)\s+Display"
                         r"(?:Manager|Runtime)\b", text):
                parallel.append(path.relative_to(ROOT).as_posix())
        self.assertEqual(definitions, ["assistant/frontend/display/DisplayHost.h"])
        self.assertEqual(parallel, [],
                         "the DisplayHost is the single lifecycle owner")


if __name__ == "__main__":
    unittest.main()
