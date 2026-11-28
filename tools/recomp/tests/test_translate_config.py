"""translate.py takes its inputs from a game directory's game.toml."""

import importlib.util
from pathlib import Path
import sys
import unittest

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))
import game_config  # noqa: E402

spec = importlib.util.spec_from_file_location("translate", ROOT / "tools/recomp/translate.py")
translate = importlib.util.module_from_spec(spec)
spec.loader.exec_module(translate)


class ConfigureTests(unittest.TestCase):
    def test_resumable_stacks_is_opt_in_for_main_and_auxiliary_images(self):
        cfg = game_config.load(ROOT / "games/stub")
        translate.configure(cfg)
        self.assertFalse(translate.RESUMABLE_STACKS)
        cfg["translate"]["resumable_stacks"] = True
        translate.configure(cfg)
        self.assertTrue(translate.RESUMABLE_STACKS)
        cfg["aux_modules"] = [{"key": "aux", "listings_path": Path("analysis/aux"),
                              "path": Path("original/aux.dll"), "function_alignment": 16,
                              "entry_points": [0x10001234]}]
        translate.configure_module(cfg, "aux")
        self.assertTrue(translate.RESUMABLE_STACKS)
        self.assertEqual(translate.EXTRA_ENTRY_POINTS, frozenset({0x10001234}))
        translate.configure(game_config.load(ROOT / "games/stub"))

    def test_function_alignment_follows_the_loaded_game(self):
        cfg = game_config.load(ROOT / "games/stub")
        cfg["translate"]["function_alignment"] = 4
        translate.configure(cfg)
        self.assertEqual(translate.FUNCTION_ALIGNMENT, 4)
        translate.configure(game_config.load(ROOT / "games/stub"))
        self.assertEqual(translate.FUNCTION_ALIGNMENT, 16)

    def test_entry_points_default_empty(self):
        cfg = game_config.load(ROOT / "games/stub")
        translate.configure(cfg)
        self.assertEqual(translate.EXTRA_ENTRY_POINTS, frozenset())

    def test_entry_points_read(self):
        cfg = game_config.load(ROOT / "games/stub")
        cfg["translate"]["entry_points"] = [0x4ab000, 0x4ac000]
        translate.configure(cfg)
        self.assertEqual(translate.EXTRA_ENTRY_POINTS, frozenset({0x4ab000, 0x4ac000}))

    def test_discovered_file_is_read_as_addresses(self):
        """runtime/discovery.cpp's format: address, kind, the instruction that
        named it, how many times it was reached; comments and blanks ignored."""
        import tempfile
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "discovery.txt"
            path.write_text("# a comment\n\n00994fe8 call 0080dbb4 3\n"
                            "00c2bd8c jump 00c2e98b 1  # trailing\n")
            self.assertEqual(translate.read_discovered(path), [0x994fe8, 0xc2bd8c])
            path.write_text("not an address\n")
            with self.assertRaises(translate.TranslateError):
                translate.read_discovered(path)

    def test_configure_sets_paths_and_volatile_reads(self):
        stub = (ROOT / "games/stub").resolve()
        cfg = game_config.load(stub)
        translate.configure(cfg)
        self.assertEqual(Path(translate.LISTINGS), stub / "analysis/STUB.EXE/functions")
        self.assertEqual(Path(translate.FUNCS_TSV), stub / "analysis/STUB.EXE/functions.tsv")
        self.assertEqual(Path(translate.BINARY), stub / "original/STUB.EXE")
        self.assertEqual(Path(translate.CURATED), stub / "globals.toml")
        self.assertEqual(translate.ANIMATION_COUNTER, 0x500000)
        self.assertEqual(len(translate.VISUAL_ANIMATION_READS), 0)

    def test_visual_animation_read_rewrites_the_configured_counter(self):
        cfg = game_config.load(ROOT / "games/stub")
        cfg["translate"]["animation_counter"] = 0x1234
        cfg["translate"]["volatile_reads"] = [0x10]
        translate.configure(cfg)
        body = ["c->r[0] = rd32(0x1234u);"]
        out = translate.visual_animation_read(0x10, body)
        self.assertEqual(out, ["c->r[0] = ((uint32_t)recomp_visual_animation_tick(rd32(0x1234u)));"])


class GameConfigTests(unittest.TestCase):
    def test_parallel_entries_default_empty_and_reach_the_header(self):
        spec = importlib.util.spec_from_file_location("gen_game_config",
                                                      ROOT / "tools/gen_game_config.py")
        gen = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(gen)
        cfg = game_config.load(ROOT / "games/stub")
        self.assertEqual(cfg["game"]["parallel_entries"], [])
        self.assertNotIn("RECOMP_PARALLEL_ENTRIES", gen.render_header(cfg))
        cfg["game"]["parallel_entries"] = [0x009683B0, 0x401000]
        self.assertIn('#define RECOMP_PARALLEL_ENTRIES "009683b0,00401000"',
                      gen.render_header(cfg))

    def test_threading_defaults_to_cooperative(self):
        spec = importlib.util.spec_from_file_location("gen_game_config",
                                                      ROOT / "tools/gen_game_config.py")
        gen = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(gen)
        cfg = game_config.load(ROOT / "games/stub")
        self.assertEqual(cfg["game"]["threading"], "cooperative")
        self.assertIn("#define RECOMP_THREADING_PARALLEL 0", gen.render_header(cfg))
        cfg["game"]["threading"] = "parallel"
        self.assertIn("#define RECOMP_THREADING_PARALLEL 1", gen.render_header(cfg))

    def test_main_sleep1_us(self):
        spec = importlib.util.spec_from_file_location("gen_game_config",
                                                      ROOT / "tools/gen_game_config.py")
        gen = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(gen)
        cfg = game_config.load(ROOT / "games/stub")
        self.assertEqual(cfg["game"]["main_sleep1_us"], 0)
        self.assertIn("#define RECOMP_MAIN_SLEEP1_US 0u", gen.render_header(cfg))
        cfg["game"]["main_sleep1_us"] = 100
        self.assertIn("#define RECOMP_MAIN_SLEEP1_US 100u", gen.render_header(cfg))
        self.assertIn("#define RECOMP_D3D9_DEFERRED 0", gen.render_header(cfg))
        cfg["game"]["d3d9_deferred"] = True
        self.assertIn("#define RECOMP_D3D9_DEFERRED 1", gen.render_header(cfg))

    def test_guest_size_stops_below_the_runtime_tokens(self):
        cfg = {"game": {"guest_size": 0xf0001000}}
        with self.assertRaises(ValueError):
            game_config.load_aux_modules(cfg, ROOT, "test")

    def test_import_stubs(self):
        spec = importlib.util.spec_from_file_location("gen_game_config",
                                                      ROOT / "tools/gen_game_config.py")
        gen = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(gen)
        cfg = game_config.load(ROOT / "games/stub")
        self.assertIn("#define RECOMP_STUB_IMPORTS {{0, 0, 0}}", gen.render_header(cfg))
        cfg["imports"] = {"stubs": {"a.dll": {"f": 2}}}
        self.assertIn('#define RECOMP_STUB_IMPORTS {{"a.dll", "f", 2}}', gen.render_header(cfg))

    def test_sse_modules(self):
        spec = importlib.util.spec_from_file_location("gen_game_config",
                                                      ROOT / "tools/gen_game_config.py")
        gen = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(gen)
        cfg = game_config.load(ROOT / "games/stub")
        self.assertEqual(cfg["game"]["sse_modules"], [])
        self.assertIn('#define RECOMP_SSE_MODULES ""', gen.render_header(cfg))
        cfg["game"]["sse_modules"] = ["granny2.dll"]
        self.assertIn('#define RECOMP_SSE_MODULES "granny2.dll"', gen.render_header(cfg))

    def test_parallel_entries_must_be_addresses(self):
        import tempfile
        stub = (ROOT / "games/stub").resolve()
        text = (stub / "game.toml").read_text()
        with tempfile.TemporaryDirectory() as tmp:
            import shutil
            shutil.copytree(stub, tmp, dirs_exist_ok=True)
            bad = text.replace("[game]\n", '[game]\nparallel_entries = ["0x401000"]\n', 1)
            (Path(tmp) / "game.toml").write_text(bad)
            with self.assertRaises(ValueError):
                game_config.load(Path(tmp))


if __name__ == "__main__":
    unittest.main()
