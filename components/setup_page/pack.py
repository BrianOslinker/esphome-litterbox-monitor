"""The page as the box serves it: page.html with the step files at /*STEPS*/. Also used by
tools/setup_page_test/mock.py, so no ESPHome here."""

from pathlib import Path

HERE = Path(__file__).parent


def page_source(weights):
    page = (HERE / "page.html").read_text(encoding="utf-8")
    assert page.count("/*STEPS*/") == 1
    files = ["calibrate_single.js"] + (["weights.js"] if weights else [])
    steps = "".join((HERE / name).read_text(encoding="utf-8") for name in files)
    return page.replace("/*STEPS*/", steps).encode()
