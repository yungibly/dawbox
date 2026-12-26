"""Exercise the embedded page with mock.js. No audio device or plugin is used.

Run python3 tests/ui/smoke.py with Python Playwright and Chromium installed.
Set DAWBOX_BROWSER=webkit to use Playwright's WebKit instead.
"""

import os
from pathlib import Path
import shutil

from playwright.sync_api import sync_playwright


def exercise(page):
    errors = []
    page.on("pageerror", lambda error: errors.append(str(error)))
    ui = Path(__file__).resolve().parents[2] / "src/app/ui"
    assets = {f"http://dawbox.test/{file.name}": file for file in ui.iterdir()}
    page.route("**/*", lambda route: route.fulfill(path=assets[route.request.url])
               if route.request.url in assets else route.abort())
    page.goto("http://dawbox.test/index.html")
    press = page.keyboard.press
    expect = page.wait_for_function

    def first(selector):
        return page.locator(selector).first

    expect("window.dawboxSelfTest?.().tracks === 4")
    assert page.locator(".clip canvas").count() == 5
    page.click("#file")
    page.get_by_role("button", name="About Dawbox").click()
    assert "GNU AGPL version 3" in page.inner_text("#menu")
    assert page.get_by_role("button", name="Source and release notes").is_visible()
    press("Escape")

    for width, height in [(760, 360), (900, 450), (1440, 900), (1120, 640)]:
        page.set_viewport_size({"width": width, "height": height})
        expect("document.body.scrollWidth === innerWidth && $('bar').scrollWidth === innerWidth")
        assert page.evaluate("""['file','play','tempo','loopFrom','loopBars','library'].every(id => {
            const rect = $(id).getBoundingClientRect();
            return rect.width > 18 && rect.right <= innerWidth;
        })""")

    # Change the mixer without rebuilding thumbnails or losing keyboard focus.
    page.evaluate("window.original = document.querySelector('canvas')")
    first(".track button.value").click()
    page.fill("input.value", "-6.5")
    press("Enter")
    expect("state.tracks[0].gain === -6.5")
    first(".track button.value").click()
    page.fill("input.value", "3")
    press("Escape")
    first(".mute").click()
    expect("state.tracks[0].mute && document.querySelector('.track').classList.contains('silent')")
    assert page.evaluate("state.tracks[0].gain === -6.5")
    press("s")
    expect("state.tracks[0].solo && document.querySelectorAll('.silent').length >= 3")
    page.locator(".solo").nth(1).click()
    expect("state.tracks[0].solo && state.tracks[1].solo")
    press("Shift+s")
    expect("!state.tracks[0].solo && state.tracks[1].solo")
    first(".solo").click(modifiers=["Shift"])
    expect("state.tracks[0].solo && !state.tracks[0].mute && !state.tracks[1].solo")
    first(".power").click()
    expect("state.tracks[0].plugins[0].bypass && document.querySelector('.bypassed')")
    assert page.evaluate("window.original === document.querySelector('canvas')")
    page.dblclick(".track:first-child .track-name")
    page.fill("input.track-name", "Test take")
    press("Enter")
    expect("state.tracks[0].name === 'Test take'")
    page.click(".sidechain")
    page.get_by_role("button", name="None", exact=True).click()
    expect("!state.tracks[0].plugins[1].sidechain")

    # Updates on disk must not replace live controls or disappear with a notice.
    page.evaluate("""() => {
        const latest = JSON.parse(JSON.stringify(state));
        latest.tracks[0].plugins[0].diskStatus = 'changed';
        latest.tracks[0].plugins[1].diskStatus = 'missing';
        window.liveEditor = document.querySelector('.editor');
        onState(latest);
        showStatus();
    }""")
    assert page.locator(".disk:visible").all_text_contents() == ["Changed", "Missing"]
    assert page.evaluate("window.liveEditor === document.querySelector('.editor')")
    first(".disk:visible").click()
    expect("!document.querySelector('.disk:not([hidden])')")

    # Seek and loop from the ruler in both directions.
    rect = page.locator("#ruler").bounding_box()
    start = rect["x"] + rect["width"] / 4
    y = rect["y"] + 8
    page.mouse.click(start, y)
    expect("$('position').textContent === '2.1'")
    page.mouse.move(start + rect["width"] / 2, y)
    page.mouse.down()
    page.mouse.move(start, y)
    page.mouse.up()
    expect("state.loop.start === 4 && state.loop.end === 12")
    expect("!$('renderRange').hidden")
    assert page.evaluate("state.render.from === 0 && state.render.beats === 16")
    page.click("#renderRange")
    page.get_by_role("button", name="Use loop for render").click()
    expect("state.render.from === 4 && state.render.beats === 8 && state.render.tail === 2")
    assert page.locator("#renderRange").is_hidden()
    page.mouse.click(start + rect["width"] * 5 / 8, y)  # Beat 14 is outside the loop.
    press("Space")
    expect("$('play').classList.contains('playing')")
    assert page.evaluate("parseFloat($('position').textContent) >= 4")
    press("Space")
    expect("!$('play').classList.contains('playing')")
    first(".clip").click()
    expect("state.loop.start === 0 && state.loop.end === 16")
    assert page.evaluate("state.render.from === 0 && state.render.beats === 16 && $('renderRange').hidden")
    press("l")
    expect("!state.loop.on")
    press("Space")
    expect("$('play').classList.contains('playing')")
    press("Space")
    expect("!$('play').classList.contains('playing')")
    # Hold the true peak while starting the meter decay from the visible top.
    assert page.evaluate("""() => {
        const meter = makeMeter();
        meter.update(1000);
        meter.update(0);
        return meter.node.querySelector('.peak').textContent === '60.0' &&
            meter.node.querySelector('i').style.transform !== 'translateX(100%)';
    }""")
    page.evaluate("onMeters({beat:1, playing:false, peaks:[0,0,0,0], master:1.5})")
    assert page.locator("#master .over").count() == 1
    page.click("#master .peak")
    assert page.locator("#master .over").count() == 0

    # The editor and the track thumbnail follow note changes and undo.
    first(".clip.notes").click()
    expect("dawboxSelfTest().notes === 8")
    # At the native minimum size the sticky ruler and the roll must leave
    # room for power and editor buttons on the track being edited.
    for width, height in [(760, 360), (740, 320)]:
        page.set_viewport_size({"width": width, "height": height})
        expect("""['.power', '.editor'].every(selector => {
            const button = document.querySelector('.track.active ' + selector);
            const b = button.getBoundingClientRect();
            return b.top >= $('ruler-row').getBoundingClientRect().bottom &&
                b.bottom <= $('notes').getBoundingClientRect().top &&
                button.contains(document.elementFromPoint(b.x + b.width / 2, b.y + b.height / 2));
        })""")
    page.click(".track.active .power")
    expect("state.tracks[2].plugins[0].bypass && editing.track === 2")
    page.set_viewport_size({"width": 1120, "height": 640})
    press("Control+a")
    press("ArrowUp")
    expect("openClip().notes[0].note === 58")
    page.click("#undo")
    expect("openClip().notes[0].note === 57")
    page.click("#redo")
    expect("openClip().notes[0].note === 58")
    press("Delete")
    expect("openClip().notes.length === 0")
    press("Control+z")
    expect("openClip().notes.length === 8")
    press("Escape")
    expect("$('notes').hidden")

    # An extra labeled build can be removed. A build in use cannot.
    press("p")
    # Closing the roll can deliver a deferred scroll after the next shortcut.
    page.evaluate("$('session').dispatchEvent(new Event('scroll'))")
    expect("document.activeElement.type === 'search'")
    assert page.locator(".remove").count() == 0
    page.fill(".install input", "test B")
    page.click(".install button")
    expect("state.available.length === 6")
    page.fill("#menu input[type=search]", "test b")
    assert page.locator(".build").count() == 1
    page.click(".remove")
    expect("state.available.length === 5")
    press("Escape")
    page.click("#master .add-plugin")
    page.fill("#menu input[type=search]", "softer")
    press("Enter")
    expect("state.master.plugins[0]?.label === 'softer-reverb'")

    # Check transitions into and out of the blank window, including its
    # compact size, where every essential control must remain reachable.
    page.set_viewport_size({"width": 760, "height": 360})
    press("Control+n")
    expect("!$('empty').hidden")
    page.click("#addInstrument")
    press("Enter")
    expect("state.tracks.length === 1 && state.tracks[0].clips[0].notes.length === 1")

    # Type two notes before the first reply and a third between replies.
    # Defer only the mock's setNotes calls. Its normal holdKey snapshots
    # also arrive while edits are pending, just as on a slow desktop.
    first(".clip.notes").click()
    page.evaluate("""() => {
        const sendNow = backend.emitEvent;
        const queue = [];
        backend.emitEvent = (event, command) => {
            if (command.do === 'setNotes') queue.push(JSON.parse(JSON.stringify(command)));
            else sendNow(event, command);
        };
        window.deliverNote = () => sendNow('command', queue.shift());
        window.endDelay = () => { backend.emitEvent = sendNow; };
        addNote({note: 61, at: 0});
        addNote({note: 62, at: 0});
        deliverNote();
    }""")
    expect("openClip().notes.length === 2")
    page.evaluate("""() => {
        addNote({note: 63, at: 0});
        deliverNote();
        deliverNote();
        endDelay();
    }""")
    expect("openClip().notes.at(-1).note === 63")
    assert page.evaluate("openClip().notes.map(n => n.note)") == [60, 61, 62, 63]
    assert page.evaluate("!editing.pending && sameNotes(editing.notes, openClip().notes)")
    page.click("#notes-close")

    page.click("#addAudio")
    expect("state.tracks.length === 2")
    # A looping audio source and a simultaneous note clip both stay reachable.
    page.evaluate('''() => {
        const track = state.tracks[0];
        const clips = [state.tracks[1].clips[0], ...track.clips];
        onState({...state, tracks: [{...track, clips}]});
    }''')
    expect("document.querySelectorAll('.clip').length === 2")
    audio = first(".clip:not(.notes)").bounding_box()
    midi = first(".clip.notes").bounding_box()
    assert audio["y"] + audio["height"] <= midi["y"]
    assert not errors and not page.evaluate("dawboxSelfTest().errors"), errors


if __name__ == "__main__":
    with sync_playwright() as playwright:
        browser = os.getenv("DAWBOX_BROWSER", "chromium")
        engine = getattr(playwright, browser)
        executable = None if Path(engine.executable_path).exists() else shutil.which(browser)
        with engine.launch(executable_path=executable) as instance:
            exercise(instance.new_page())
    print("dawbox UI smoke passed")
