"""Run the pinned interactive Host with the Vibe Pod gamepad keyboard layout."""

from pathlib import Path
import sys
import tempfile


def gamepad_page(serve):
    # The pinned Host embeds its default HTML in serve_interactive_preview.
    # Reuse that UI and its existing input endpoint for the new keyboard profile.
    page = next((value for value in serve.__code__.co_consts
                 if isinstance(value, str) and value.startswith("<!doctype html>")), "")
    edits = (
        ("jump=held.has(' ')||held.has('w')||held.has('arrowup')", "jump=held.has(' ')"),
        ("fire=held.has('f')||held.has('control')", "fire=held.has('w')||held.has('arrowup')"),
        ("if(down&&!held.has(k)&&k==='p')control(paused?'resume':'pause');",
         "if(down===held.has(k))return;"),
        ("if(down&&!held.has(k)&&k==='enter')control('continue');", ""),
        ("down?held.add(k):held.delete(k);sendInput()}",
         "down?held.add(k):held.delete(k);"
         "sendInput(k==='p'||k==='enter'?[{code:k==='p'?3:4,pressed:down}]:[])}"),
        ("async function sendInput()", "async function sendInput(actions=[])"),
        ("JSON.stringify({left,right,jump,back,fire,", "JSON.stringify({actions,left,right,jump,back,fire,"),
        ("held.clear();pointers.clear()", "held.clear();pointers.clear();"
         "sendInput([{code:3,pressed:false},{code:4,pressed:false}])"),
        ("'Keyboard: A/D move · W/Space action · S back · Shift sprint · Q/E strafe · F fire'",
         "'Arrow keys or WASD: move · Space: primary · P: pause · Enter: start'"),
    )
    for old, new in edits:
        if page.count(old) != 1:
            raise RuntimeError("The pinned Host keyboard page changed. Check the SDK toolchain lock.")
        page = page.replace(old, new)
    return page


def main():
    engine = Path(sys.argv.pop(1)).resolve()
    sys.path.insert(0, str(engine / "host"))
    import run_game

    serve = run_game.serve_interactive_preview

    def serve_gamepad(listen, port, runtime, project_page=None):
        if project_page is not None and project_page.is_file():
            return serve(listen, port, runtime, project_page)
        with tempfile.TemporaryDirectory(prefix="vibepod-host-gamepad-") as directory:
            page = Path(directory) / "index.html"
            page.write_text(gamepad_page(serve), encoding="utf-8")
            return serve(listen, port, runtime, page)

    run_game.serve_interactive_preview = serve_gamepad
    return run_game.main()


if __name__ == "__main__":
    raise SystemExit(main())
