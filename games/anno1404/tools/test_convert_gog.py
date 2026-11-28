"""Conversion guards: original data, customized profiles and plans stay safe."""

import hashlib
import importlib.util
from pathlib import Path

import pytest

SPEC = importlib.util.spec_from_file_location("anno_convert_gog", Path(__file__).with_name("convert_gog.py"))
convert = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(convert)


def test_profile_copy_preserves_customizations_and_omits_private_outputs(tmp_path):
    source, dest = tmp_path / "source", tmp_path / "work"
    source.mkdir()
    (source / "game.toml").write_text("authored profile")
    for name in ["original", "analysis", "build", "dist"]:
        (source / name).mkdir()
        (source / name / "private").write_text("must not copy")
    convert.copy_profile(source, dest)
    assert (dest / "game.toml").read_text() == "authored profile"
    assert all(not (dest / name).exists() for name in ["original", "analysis", "build", "dist"])
    (dest / "game.toml").write_text("player customization")
    with pytest.raises(ValueError, match="Preserving customized"):
        convert.copy_profile(source, dest)
    assert (dest / "game.toml").read_text() == "player customization"


def test_work_and_release_directories_cannot_overlap_source_or_originals(tmp_path):
    with pytest.raises(ValueError, match="source checkout"):
        convert.checked_work_dir(convert.KIT / "generated")
    original = tmp_path / "original"
    with pytest.raises(ValueError, match="separate directory trees"):
        convert.checked_work_dir(original / "build", original)
    with pytest.raises(ValueError, match="separate directory trees"):
        convert.checked_work_dir(tmp_path, original)


def test_installer_plan_does_not_extract_create_work_or_run_helpers(tmp_path, monkeypatch, capsys):
    installer = tmp_path / "GOG installer (owned copy).exe"
    installer.write_bytes(b"plan only")
    work = tmp_path / "conversion work"
    monkeypatch.setattr(convert, "run", lambda *_: pytest.fail("plan executed a tool"))
    assert convert.main(["--installer", str(installer), "--work-dir", str(work), "--plan"]) == 0
    output = capsys.readouterr().out
    assert "anno1404-venice" in output and "tools/recomp/package.py" in output
    assert not work.exists()
    assert installer.read_bytes() == b"plan only"


def test_supported_executable_and_auxiliary_hashes_are_both_required(tmp_path, monkeypatch):
    original = tmp_path / "app"
    (original / "bin").mkdir(parents=True)
    (original / "maindata").mkdir()
    (original / "Anno4.exe").write_bytes(b"supported executable")
    dll = original / "bin/granny2.dll"
    dll.write_bytes(b"supported DLL")
    cfg = {"game": {"executable": "Anno4.exe", "sha256": hashlib.sha256(b"supported executable").hexdigest()},
           "setup": {"required_dirs": ["bin", "maindata"]},
           "aux_modules": [{"key": "granny2", "sha256": hashlib.sha256(b"supported DLL").hexdigest(),
                            "path": tmp_path / "some-other-existing-install/granny2.dll"}],
           "modules": {"aux": {"granny2": {"path": "original/bin/granny2.dll"}}}}
    monkeypatch.setattr(convert.game_config, "load", lambda _: cfg)
    assert convert.find_install(tmp_path, ["anno1404"]) == original
    dll.write_bytes(b"different edition DLL")
    with pytest.raises(ValueError, match="auxiliary module"):
        convert.validate_install(original, ["anno1404"])
    dll.write_bytes(b"supported DLL")
    (original / "Anno4.exe").write_bytes(b"History Edition")
    with pytest.raises(ValueError, match="Unsupported Anno4.exe"):
        convert.validate_install(original, ["anno1404"])


def test_work_profile_symlink_cannot_send_outputs_into_source(tmp_path):
    linked = tmp_path / "games"
    linked.symlink_to(convert.KIT / "games", target_is_directory=True)
    with pytest.raises(ValueError, match="source checkout"):
        convert.copy_profile(convert.KIT / "games/anno1404", linked / "anno1404")


def test_existing_packaging_stage_is_preserved(tmp_path):
    installer = tmp_path / "setup.exe"
    installer.write_bytes(b"plan only")
    work = tmp_path / "work"
    stage = work / "releases/stage-macos"
    stage.mkdir(parents=True)
    keep = stage / "unfinished work"
    keep.write_text("preserve")
    with pytest.raises(SystemExit) as error:
        convert.main(["--installer", str(installer), "--work-dir", str(work), "--plan"])
    assert error.value.code == 1
    assert keep.read_text() == "preserve"
