"""Q-Link maps in the MPC's own convention (as gen_ui.py and the stock skins): "Bank Direction": "Column".

The 16 Q-Links form a 4 x 4 grid numbered from the bottom row up (top-left = Q-Link 13). With Column banks,
bank b (0-3) is grid column b, top to bottom Q-Links 13+b, 9+b, 5+b, 1+b; a 4-knob MPC drives one bank at a
time and outlines qlinkBoundsData[b]. So controls given as blocks of four (block b = params[4b:4b+4], in
reading order) map to bank b, and the page's qlinkBoundsData must list one rectangle per block, in order.
(0.3.0 / 0.7.x used "RowTopDown" with Q-Links 1-16 in reading order: the outline ran one bank ahead.)"""
import gen_ui as ui


def qlink_of(i):
    """Q-Link number for control i (0-15) in block-of-four order."""
    b, j = divmod(i, 4)
    return 13 - 4 * j + b


def column_qlinks(params):
    """Obj 'Q-Link n' -> parameter index (-1 = none) for up to 16 params in block order."""
    m = {qlink_of(i): p for i, p in enumerate(params[:16]) if p is not None and p >= 0}
    return ui.Obj(('Q-Link %d' % q, m.get(q, -1)) for q in range(1, 17))


def tab_map(tab, params, sub=1):
    return ui.obj(('Tab', tab), ('SubTab', sub), ('Bank Direction', 'Column'), ('Q-Links', column_qlinks(params)))
