// Full screen, for the editor and the replay viewer: in the launcher its window does it, in a browser the page itself.
/** F11 and the button switch it. Gives a function: true, false, or nothing for the other way round. */
export function fullScreen(button, inside) {
  const full = async on => {
    if (inside()) { try { await fetch('/api/full', { method: 'POST', body: JSON.stringify({ on: typeof on === 'boolean' ? on : null }) }); } catch { } return; }
    const now = !!document.fullscreenElement; if (now === on) return; try { now ? await document.exitFullscreen() : await document.documentElement.requestFullscreen(); } catch { }
  };
  button.onclick = () => { button.blur(); full(); }; addEventListener('keydown', e => { if (e.key !== 'F11' || e.repeat) return; e.preventDefault(); e.stopPropagation(); full(); }, true); return full;
}
