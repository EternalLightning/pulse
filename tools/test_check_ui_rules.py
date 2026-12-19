#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
import unittest

from check_ui_rules import check_string_range, diagnostics


class UiRulesTest(unittest.TestCase):
    def test_localization_upper_bound(self):
        header = "#define IDS_LOCALIZATION_LAST 1002\n#define IDS_ITEM 1002\n"
        self.assertFalse(list(check_string_range(header)))
        errors = list(check_string_range(header + "#define IDS_LABEL 1003\n"))
        self.assertIn("IDS_LABEL", errors[0])

    def scan(self, source, limits=None, path="ui/panel.cpp"):
        return list(diagnostics(path, source, limits or {}))

    def test_paint_and_worker(self):
        code = """void ReadWorker() { CreateFileW(p); }
        void Renderer::DrawList(
            int count) const noexcept {
            if (count) { ::GetFileAttributesExW(p, level, out); }
            std::filesystem::file_size(p);
        }
        void Worker() { Sleep(5); }"""
        errors = self.scan(code)
        self.assertEqual(len(errors), 2)
        self.assertIn(":4: [blocking]", errors[0])
        self.assertIn(":5: [blocking]", errors[1])

    def test_paint_calls_in_worker_conditions(self):
        self.assertFalse(self.scan("""
            void Worker() {
                if (RenderReady()) { ReadFile(h); }
                while (worker.DrawPending(Check(x))) { Sleep(1); }
            }
        """))
        self.assertEqual(len(self.scan("""
            void Panel::Paint(void (*callback)(int)) const noexcept {
                if (RenderReady()) { ReadFile(h); }
            }
        """)), 1)

    def test_skip_literals_comments_and_declarations(self):
        self.assertFalse(self.scan(r'''
            void DrawButton();
            void Paint() {
                /* Sleep(2); */ auto x = R"tag(" } CreateFileW() ")tag";
                char y = '}'; // HexColor(0xffffff)
                auto s = L"\"{}\""; painter.DrawButton(x);
                auto t = "processName == \"helper.exe\"";
                // host == L"test.exe"
            }
            void Read() { ReadFile(h); }
        '''))

    def test_independent_rules(self):
        for rule, code in {
            "process": 'if (processName == L"tool.exe") return;',
            "resolution": "if (screen_width == 1920) return;",
            "control": "void Panel::DrawCheckbox() {}",
            "easing": "static float LocalEaseOut(float t) { return t; }",
            "timer": "SetTimer(hwnd, kScrollTimer, 16, nullptr);",
            "blocking": "void Render() override { Sleep(20); }",
            "color": "auto ink = HexColor(0x2244AA);",
        }.items():
            with self.subTest(rule=rule):
                self.assertIn(f"[{rule}]", self.scan(code)[0])

    def test_existing_counts_and_semantic_tokens(self):
        code = "auto ink = RGB(11, 22, 33);\n"
        self.assertFalse(self.scan(code, {"color": 1}))
        self.assertIn(":2:", self.scan(code * 2, {"color": 1})[0])
        self.assertFalse(self.scan(code, path="ui/FluentTokens.h"))
        self.assertFalse(self.scan("auto ink = theme.accent; SetTimer(h, kTooltip, 600, nullptr);"))


if __name__ == "__main__":
    unittest.main()
