#!/usr/bin/env python3
"""Touch UI and Q-Link map of FM-1 Control. Original artwork, no maker's logo or panel copy.
Control names and order come from plugins/FM-1 Control/src/fm1_map.h.

    python tools/make_fm1_skin.py --params "plugins/FM-1 Control/build/params.json" --preview <folder>
"""
import argparse, json, math, re
from pathlib import Path

import gen_ui as ui
import make_prismwave_skin as pw
from qlink_columns import tab_map, column_qlinks

ROOT = Path(__file__).resolve().parents[1]
PLUGIN = ROOT / 'plugins' / 'FM-1 Control'
OUT = PLUGIN / 'skins'
W, H = 1280, 628
# Magenta, near-black and cream: the colours of Baud Girl's FM-1+VA pages. No logo or artwork of theirs is used.
BODY, CARD, EDGE = '#16151b', '#211f28', '#3d3947'
INK, SUB, HOT = '#ffffe6', '#b5b0bd', '#c22484'
HEAD = '#f062b6'       # small headings: the magenta, lighter so that it reads at this size
KEY, RIM, WELL = '#2f2c38', '#5c5668', '#0e0d12'   # buttons, their outline, value fields
VAL = 'ffffb8df'
pw.A_FOCUS = 'ff' + HEAD[1:]
P_STATUS, P_DEVICE, P_OUT, P_IN, P_CARD, P_MIDI, P_FX, P_NOTES, P_PRESET, P_ALL, CTL = range(11)
FRAMES, KN = 128, 96


def table():
    src = (PLUGIN / 'src' / 'fm1_map.h').read_text()
    ctl = re.findall(r'\{(?:Main|Fx), *(\d+), *"(\w+)", *"[^"]+", *"([^"]+)", *(\w+),', src)
    btn = re.findall(r'\{(\d+), "(b_\w+)", "([^"]+)"\}', src)
    c = {cid: (CTL + i, label.strip(), kind) for i, (_, cid, label, kind) in enumerate(ctl)}
    b = {bid: (CTL + len(ctl) + i, name) for i, (_, bid, name) in enumerate(btn)}
    return c, b


C, B = table()
P_LEVEL = CTL + len(C) + len(B)
P_AUDIO = P_LEVEL + 1
P_LANG = P_AUDIO + 1   # 0 = French, 1 = English
P_LKNOB, P_PKNOB, P_TAB, P_LPREV, P_LNEXT, P_PPREV, P_PNEXT, P_RANDOM, P_FAV, P_SCAN, P_RESEND, P_KEYS, P_KEY = range(P_LANG + 1, P_LANG + 14)
P_NOW, P_INFO, P_LPAGE, P_PPAGE, P_QUERY = range(P_KEY + 1, P_KEY + 6)
P_ROW = P_QUERY + 1    # 16 lines on the left, then 48 patches
P_CELL = P_ROW + 16
KEYS = '1234567890ABCDEFGHIJKLMNOPQRSTUVWXYZ &|!<#='   # kKeyChars of FM1Control.cpp
LANG = 0               # language the pages are being drawn in


def tr(fr, en):
    return en if LANG else fr


def data_handle():
    return ui.obj(('version', 1), ('handleName', 'Data'))


def image(name, bounds, only=None):
    return pw.entry('img', 'Image', ui.obj(('version', 2), ('imageType', 'Regular'), ('colour', '0'), ('image', name)), bounds, invalidating=only)


def field_img(w, h):
    im, d = pw.canvas(w, h, (0, 0, 0, 0))
    pw.rrect(d, (1, 1, w - 1, h - 1), WELL, RIM, 1.2, 6)
    return pw.finish(im, w, h)


def knob_frame(v):
    im, d = pw.canvas(KN, KN)
    c, r = KN / 2, KN / 2 - 6
    box = pw.sc((c - r, c - r, c + r, c + r))
    d.arc(box, 135, 405, fill=EDGE, width=round(6 * pw.S))
    if v > 0:
        d.arc(box, 135, 135 + 270 * v, fill=HOT, width=round(6 * pw.S))
    rb = r - 11
    d.ellipse(pw.sc((c - rb, c - rb, c + rb, c + rb)), fill=KEY, outline=RIM, width=pw.S)
    a = math.radians(135 + 270 * v)
    pw.line(d, [(c + math.cos(a) * rb * .35, c + math.sin(a) * rb * .35),
                (c + math.cos(a) * rb * .9, c + math.sin(a) * rb * .9)], INK, 4)
    return pw.finish(im, KN, KN)


def button_art(stem, w, h, caption, size=18):
    for lit in (True, False):
        im, d = pw.canvas(w, h, (0, 0, 0, 0))
        pw.rrect(d, (1, 1, w - 1, h - 1), HOT if lit else KEY, HOT if lit else RIM, 1.4, 8)
        pw.text(d, (w / 2, h / 2), caption[0] if lit else caption[1], size, 'bold', INK if lit else INK, 'mm')
        pw.finish(im, w, h).save(OUT / ('%s-%s.png' % (stem, 'on' if lit else 'off')))


class Page:
    def __init__(self, name, title, sub, tag=True):
        self.name, self.kids, self.defs, self.params, self.qb = name, [], [], [], []
        self.im, self.d = pw.canvas(W, H, pw.hex_rgb(BODY))
        pw.text(self.d, (24, 24), title, 21, 'black', INK, 'lm')
        if not tag:
            return
        pw.rrect(self.d, (300, 10, 536, 38), HOT, None, 1, 14)
        pw.text(self.d, (418, 24), tr('COMPATIBLE BAUD GIRL', 'BAUD GIRL COMPATIBLE'), 14, 'bold', INK, 'mm')
        pw.text(self.d, (W - 24, 24), sub, 14, 'medium', SUB, 'rm')

    def block(self, i, title, note=''):
        """One of four cards (2 x 2); returns its top-left corner."""
        x, y = 16 + (i % 2) * 628, 48 + (i // 2) * 288
        pw.rrect(self.d, (x, y, x + 620, y + 280), CARD, EDGE, 1.2, 10)
        pw.text(self.d, (x + 20, y + 24), title, 17, 'bold', HEAD, 'lm')
        if note:
            pw.text(self.d, (x + 600, y + 24), note, 14, 'medium', SUB, 'rm')
        return x, y

    def two(self, name, typ, param, x, y, w, h):
        """A control whose art exists in both languages: typ-fr and typ-en, one of them hidden."""
        for k, code in enumerate(('fr', 'en')):
            self.kids.append(pw.entry(name + code, '%s-%s' % (typ, code), data_handle(), '%d %d %d %d' % (x, y, w, h), [('Data', 'Parameter %d' % param)],
                                      'Yes', ['IndexedEnabling/%d/2/Parameter %d' % (k, P_LANG)], 'Hide'))

    def choice(self, param, stem, value, count, x, y, w, h, fr, en, size):
        """One of several exclusive buttons."""
        for code, t in (('fr', fr), ('en', en)):
            button_art('%s-%s' % (stem, code), w, h, (t, t), size)
            self.defs.append(('%s-%s' % (stem, code), ui.component_definition([], [pw.focus(w, h), pw.entry('button', 'Button', ui.button_data(
                '%s-%s-on.png' % (stem, code), '%s-%s-off.png' % (stem, code), value, count), '0 0 %d %d' % (w, h))], '0')))
        self.two(stem, stem, param, x, y, w, h)

    def heart(self, param, x, y, w, h, fr, en):
        """Favourite: a heart, filled when the current patch is one."""
        for code, t in (('fr', fr), ('en', en)):
            for lit in (True, False):
                im, d = pw.canvas(w, h, (0, 0, 0, 0))
                pw.rrect(d, (1, 1, w - 1, h - 1), INK if lit else KEY, INK if lit else RIM, 1.4, 8)
                pts = [(22 + 11 * math.sin(a) ** 3, h / 2 - .7 * (13 * math.cos(a) - 5 * math.cos(2 * a) - 2 * math.cos(3 * a) - math.cos(4 * a)))
                       for a in (k * math.pi / 40 for k in range(81))]
                if lit:
                    d.polygon([pw.sc(q) for q in pts], fill=HOT)
                pw.line(d, pts, HOT if lit else INK, 2)
                pw.text(d, (w / 2 + 16, h / 2), t, 15, 'bold', HOT if lit else INK, 'mm')
                pw.finish(im, w, h).save(OUT / ('dxHeart-%s-%s.png' % (code, 'on' if lit else 'off')))
            self.defs.append(('dxHeart-' + code, ui.component_definition([], [pw.focus(w, h), pw.entry('button', 'Button', ui.button_data(
                'dxHeart-%s-on.png' % code, 'dxHeart-%s-off.png' % code, 1, 1), '0 0 %d %d' % (w, h))], '0')))
        self.two('heart', 'dxHeart', param, x, y, w, h)

    def keyboard(self):
        """Typed search, over the lower half of the page: AZERTY in French, QWERTY in English. The lists above it follow every key."""
        kw, kh, top = 116, 58, 236
        def art(stem, w, cap, hot=False):
            for lit in (True, False):
                im, d = pw.canvas(w, kh, (0, 0, 0, 0))
                pw.rrect(d, (1, 1, w - 1, kh - 1), HOT if lit or hot else KEY, RIM, 1.4, 8)
                pw.text(d, (w / 2, kh / 2), cap, 24 if len(cap) == 1 else 16, 'bold', INK, 'mm')
                pw.finish(im, w, kh).save(OUT / ('%s-%s.png' % (stem, 'on' if lit else 'off')))
        for k, (code, rows, names) in enumerate((
                ('fr', ('1234567890', 'AZERTYUIOP', 'QSDFGHJKLM', 'WXCVBN'), {'<': 'EFFACER', ' ': 'ESPACE', '&': 'ET', '|': 'OU', '!': 'SAUF', '#': 'VIDER', '=': 'FERMER'}),
                ('en', ('1234567890', 'QWERTYUIOP', 'ASDFGHJKL', 'ZXCVBNM'), {'<': 'DELETE', ' ': 'SPACE', '&': 'AND', '|': 'OR', '!': 'NOT', '#': 'CLEAR', '=': 'CLOSE'}))):
            im, d = pw.canvas(1272, 388, pw.hex_rgb('#100f15'))
            pw.rrect(d, (1, 1, 1271, 387), '#100f15', HOT, 2, 8)
            pw.rrect(d, (16, 12, 1256, 56), WELL, RIM, 1.2, 6)
            pw.text(d, (30, 34), ('CHERCHER' if code == 'fr' else 'SEARCH'), 15, 'bold', HEAD, 'lm')
            pw.finish(im, 1272, 388).save(OUT / ('dxBoard-%s.png' % code))
            kids = [pw.entry('panel', 'Image', ui.obj(('version', 2), ('imageType', 'Regular'), ('colour', '0'), ('image', 'dxBoard-%s.png' % code)), '0 0 1272 388'),
                    pw.entry('query', 'Label', ui.label_data('Value', 'ff' + INK[1:], 24.0, 'left verticallyCentred'), '150 12 1090 44', [('Data', 'Parameter %d' % P_QUERY)])]
            def key(c, x, y, w):
                stem = 'dxKey%d-%s-%d' % (KEYS.index(c), code if c in names else 'x', w)
                art(stem, w, names.get(c, c), c == '=')
                kids.append(pw.entry('key %d' % KEYS.index(c), 'Button', ui.button_data(stem + '-on.png', stem + '-off.png', KEYS.index(c) + 1, len(KEYS) + 1),
                                     '%d %d %d %d' % (x, y, w, kh), [('Data', 'Parameter %d' % P_KEY)]))
            for r, line in enumerate(rows):
                x0 = 16 + (kw + 8) * (10 - len(line)) / 2 if r == 2 else 16
                for i, c in enumerate(line):
                    key(c, round(x0 + i * (kw + 8)), 64 + r * (kh + 6), kw)
            x = 16 + len(rows[3]) * (kw + 8)
            y = 64 + 3 * (kh + 6)
            key('<', x, y, 1256 - x)
            y += kh + 6
            x = 16
            for c, w in ((' ', 364), ('&', 116), ('|', 116), ('!', 116), ('#', 240), ('=', 248)):
                key(c, x, y, w)
                x += w + 8
            self.defs.append(('dxBoard-' + code, ui.component_definition([], kids, '0')))
            self.kids.append(pw.entry('board ' + code, 'dxBoard-' + code, data_handle(), '4 %d 1272 388' % top, [('Data', 'Parameter %d' % P_KEYS)], 'No',
                                      ['IndexedEnabling/1/2/Parameter %d' % P_KEYS, 'IndexedEnabling/%d/2/Parameter %d' % (k, P_LANG)], 'Hide'))

    def button(self, param, stem, x, y, w, h, caption, size=18, toggle=False, words=None):
        if words:
            for code, t in (('fr', words[0]), ('en', words[1])):
                button_art('%s-%s' % (stem, code), w, h, (caption[0], t), size)
                self.defs.append(('%s-%s' % (stem, code), ui.component_definition([], [pw.focus(w, h), pw.entry('button', 'Button', ui.button_data(
                    '%s-%s-on.png' % (stem, code), '%s-%s-off.png' % (stem, code), 1, 2), '0 0 %d %d' % (w, h))], '0')))
            self.two(stem, stem, param, x, y, w, h)
            return
        """toggle: each tap flips On/Off (group of 1). Otherwise a tap only sets 1; the plugin releases it."""
        button_art(stem, w, h, caption, size)
        self.defs.append((stem, ui.component_definition([ui.action('Mouse Down', 'Q-Link', 'Data', '')], [
            pw.focus(w, h),
            pw.entry('button', 'Button', ui.button_data(stem + '-on.png', stem + '-off.png', 1, 1 if toggle else 2), '0 0 %d %d' % (w, h))], '0')))
        self.kids.append(pw.entry(stem, stem, data_handle(), '%d %d %d %d' % (x, y, w, h),
                                  [('Data', 'Parameter %d' % param)], 'Yes', None, 'Hide'))

    def touch_row(self, param, typ, x, y, w, h, size):
        """A line of text from the plugin that lights when selected. The clear button lies over the text."""
        pw.rrect(self.d, (x, y, x + w, y + h), KEY, EDGE, 1.1, 6)
        if typ not in dict(self.defs):
            for lit in (True, False):
                im, d = pw.canvas(w, h, (0, 0, 0, 0))
                pw.rrect(d, (1, 1, w - 1, h - 1), (194, 36, 132, 64) if lit else (255, 255, 255, 3), HOT if lit else None, 2.2, 6)
                pw.finish(im, w, h).save(OUT / ('%s-%s.png' % (typ, 'on' if lit else 'off')))
            self.defs.append((typ, ui.component_definition([], [
                pw.focus(w, h), pw.entry('text', 'Label', ui.label_data('Value', 'ff' + INK[1:], size, 'left verticallyCentred'), '12 0 %d %d' % (w - 16, h)),
                pw.entry('button', 'Button', ui.button_data(typ + '-on.png', typ + '-off.png', 1, 2), '0 0 %d %d' % (w, h))], '0')))
        self.kids.append(pw.entry('%s %d' % (typ, param), typ, data_handle(), '%d %d %d %d' % (x, y, w, h),
                                  [('Data', 'Parameter %d' % param)], 'Yes', None, 'Hide'))

    def language(self, x, y, w, h):
        """FR | EN switch: the language in use is lit."""
        for en in (True, False):
            im, d = pw.canvas(w, h, (0, 0, 0, 0))
            pw.rrect(d, (1, 1, w - 1, h - 1), KEY, RIM, 1.4, 8)
            a = w / 2 if en else 0
            pw.rrect(d, (a + 4, 4, a + w / 2 - 4, h - 4), HOT, HOT, 1, 6)
            for k, t in enumerate(('FR', 'EN')):
                pw.text(d, (w / 4 + k * w / 2, h / 2), t, 20, 'bold', INK if k == en else INK, 'mm')
            pw.finish(im, w, h).save(OUT / ('fmLang-%s.png' % ('on' if en else 'off')))
        self.defs.append(('fmLang', ui.component_definition([ui.action('Mouse Down', 'Q-Link', 'Data', '')], [
            pw.focus(w, h),
            pw.entry('button', 'Button', ui.button_data('fmLang-on.png', 'fmLang-off.png', 1, 1), '0 0 %d %d' % (w, h))], '0')))
        self.kids.append(pw.entry('fmLang', 'fmLang', data_handle(), '%d %d %d %d' % (x, y, w, h),
                                  [('Data', 'Parameter %d' % P_LANG)], 'Yes', None, 'Hide'))

    def knob(self, param, x, y, label):
        pw.text(self.d, (x + 72, y + 14), label, 16, 'bold', INK, 'mm')
        self.kids.append(pw.entry('p%d' % param, 'fmKnob', data_handle(), '%d %d 144 144' % (x, y + 30),
                                  [('Data', 'Parameter %d' % param)], 'Yes', None, 'Hide'))

    def four(self, i, title, items, note=''):
        x, y = self.block(i, title, note)
        for k, (cid, label) in enumerate(items):
            param, _, kind = C[cid]
            cx, cy = x + 22 + k * 144, y + 62
            if kind == 'Toggle':
                pw.text(self.d, (cx + 72, cy + 14), label, 16, 'bold', INK, 'mm')
                self.button(param, 'fmToggle', cx + 14, cy + 44, 116, 68, ('ON', 'OFF'), 20, True)
            else:
                self.knob(param, cx, cy, label)
            self.params.append(param)
        self.qb.append('%d %d 588 184' % (x + 16, y + 56))


def preset_box(pg, x, y):
    pg.kids.append(pw.entry('preset', 'fmPreset', data_handle(), '%d %d 176 84' % (x, y),
                            [('Data', 'Parameter %d' % P_PRESET)], 'Yes', None, 'Hide'))


def pages():
    """Draws every page in the current LANG. Controls and layout are the same in both languages."""
    va = Page('VA', 'VIRTUAL ANALOG', tr('Agit sur les presets VA du FM-1', 'Acts on the FM-1\'s VA presets'))
    va.four(0, tr('OSCILLATEUR', 'OSCILLATOR'), [('va_wave', 'WAVE'), ('va_super', 'SUPER'), ('va_detune', 'DETUNE'), ('va_drift', 'DRIFT')])
    va.four(1, 'MIX', [('va_sub', 'SUB'), ('va_noise', 'NOISE'), ('va_pwm', 'PWM'), ('volume', 'VOLUME')])
    va.four(2, tr('FILTRE', 'FILTER'), [('vf_type', 'TYPE'), ('cutoff', 'CUTOFF'), ('reso', 'RESONANCE'), ('vf_env', 'ENVELOPE')])
    va.four(3, tr('FILTRE : MODULATION', 'FILTER: MODULATION'), [('vf_decay', 'DECAY'), ('vf_shape', 'SHAPE'), ('vf_vel', 'VELOCITY'), ('vf_key', 'KEY TRACK')])

    fm = Page('FM ENV', tr('FM, ENVELOPPE, LFO', 'FM, ENVELOPE, LFO'), tr('Enveloppe et LFO : presets FM, VA et 8-Bit', 'Envelope and LFO: FM, VA and 8-Bit presets'))
    # ATK and REL are KNOB 3 and 4 (CC 87, 88): the carriers' envelopes, not the preset's envelope (CC 73, 72).
    fm.four(0, tr('MACROS FM', 'FM MACROS'), [('cutoff', 'BRIGHT'), ('reso', 'FDBK'), ('knob3', 'ATK'), ('knob4', 'REL')], tr('Les 4 knobs du FM-1 (banque Preset)', 'The FM-1\'s 4 knobs (Preset bank)'))
    fm.four(1, tr('ENVELOPPE DU PRESET', 'PRESET ENVELOPE'), [('attack', 'ATTACK'), ('decay', 'DECAY'), ('sustain', 'SUSTAIN'), ('release', 'RELEASE')])
    fm.four(2, 'LFO', [('lfo_speed', 'SPEED'), ('lfo_pitch', 'PITCH MOD'), ('lfo_delay', 'DELAY'), ('lfo_cut', 'CUTOFF (VA)')])
    x, y = fm.block(3, tr('FM ET PRESET', 'FM AND PRESET'))
    fm.knob(C['fm_algo'][0], x + 14, y + 62, 'ALGORITHM')
    fm.knob(C['volume'][0], x + 158, y + 62, 'VOLUME')
    preset_box(fm, x + 320, y + 62)
    fm.button(P_ALL, 'fmSend', x + 506, y + 62, 98, 84, ('...', 'SEND ALL'), 16)
    fm.button(B['b_prev'][0], 'fmPrev', x + 320, y + 156, 137, 84, ('-', '-'), 34)
    fm.button(B['b_next'][0], 'fmNext', x + 467, y + 156, 137, 84, ('+', '+'), 34)
    fm.params += [C['fm_algo'][0], C['volume'][0], P_PRESET]
    fm.qb.append('%d %d 486 188' % (x + 10, y + 56))

    f1 = Page('FX 1', tr('EFFETS 1', 'EFFECTS 1'), tr('Les effets du preset en cours', 'The current preset\'s effects'))
    f1.four(0, 'FILTER', [('fl_on', 'ON'), ('fl_typ', 'TYPE'), ('fl_cut', 'CUTOFF'), ('fl_res', 'RESONANCE')])
    f1.four(1, 'REVERB', [('rv_on', 'ON'), ('rv_typ', 'TYPE'), ('rv_dec', 'DECAY'), ('rv_mix', 'MIX')])
    f1.four(2, 'DELAY', [('dl_on', 'ON'), ('dl_fb', 'FEEDBACK'), ('dl_rat', 'RATE'), ('dl_mix', 'MIX')])
    f1.four(3, 'DISTORTION', [('ds_on', 'ON'), ('ds_gai', 'GAIN'), ('ds_ton', 'TONE'), ('ds_lev', 'LEVEL')])

    f2 = Page('FX 2', tr('EFFETS 2 ET KNOBS', 'EFFECTS 2 AND KNOBS'), '')
    f2.four(0, 'CHORUS', [('ch_on', 'ON'), ('ch_rat', 'RATE'), ('ch_dep', 'DEPTH'), ('ch_mix', 'MIX')])
    f2.four(1, 'PHASER', [('ph_on', 'ON'), ('ph_rat', 'RATE'), ('ph_dep', 'DEPTH'), ('ph_mix', 'MIX')])
    f2.four(2, tr('LES 4 KNOBS DU FM-1', 'THE FM-1\'S 4 KNOBS'), [('knob%d' % n, 'KNOB %d' % n) for n in (1, 2, 3, 4)])
    x, y = f2.block(3, tr('BITCRUSH ET AUTRES BANQUES', 'BITCRUSH AND OTHER BANKS'))
    for i, t in enumerate([tr('Le Bitcrush n\'a pas de CC à lui.', 'Bitcrush has no CC of its own.'), tr('Choisissez sa banque de knobs sur le FM-1 :', 'Pick its knob bank on the FM-1:'),
                           tr('KNOB 1 à 4 règlent alors Bits, Sample Rate,', 'KNOB 1 to 4 then set Bits, Sample Rate,'), tr('Mix et On/Off.', 'Mix and On/Off.'), '',
                           tr('Même principe pour les autres banques (Mixer...).', 'The other banks work the same way (Mixer...).')]):
        pw.text(f2.d, (x + 24, y + 78 + i * 28), t, 17, 'medium', INK if i < 4 else SUB, 'lm')

    pn = Page('PANEL', tr('BOUTONS DU FM-1', 'FM-1 BUTTONS'), tr('Un toucher = un appui court', 'One touch = one short press'))
    rows = [['b_fx', 'b_sel', 'b_env', 'b_lfo', 'b_edit', 'b_glo', 'b_home'],
            ['b_play', 'b_rec', 'b_seq', 'b_arp', 'b_octdn', 'b_octup'],
            ['b_algdn', 'b_algup', 'b_selup', 'b_seldn', 'b_prev', 'b_next']]
    for r, row in enumerate(rows):
        bw = (1248 - 12 * (len(row) - 1)) // len(row)
        for k, bid in enumerate(row):
            name = B[bid][1]
            pn.button(B[bid][0], 'fm_' + bid, 16 + k * (bw + 12), 56 + r * 116, bw, 104, (name, name), 22)
    pw.rrect(pn.d, (16, 412, 1264, 612), CARD, EDGE, 1.2, 10)
    pw.text(pn.d, (36, 436), 'PRESET', 17, 'bold', HEAD, 'lm')
    preset_box(pn, 36, 466)
    for k, n in enumerate((1, 2, 3, 4)):
        pn.knob(C['knob%d' % n][0], 260 + k * 150, 424, 'KNOB %d' % n)
    for i, t in enumerate([tr('SAVE se fait sur le FM-1 :', 'SAVE is done on the FM-1:'), tr('le firmware ne lui donne', 'the firmware gives it'), tr('volontairement pas de CC.', 'no CC, on purpose.')]):
        pw.text(pn.d, (900, 470 + i * 28), t, 17, 'medium', SUB, 'lm')
    pn.params = [P_PRESET, -1, -1, -1] + [C['knob%d' % n][0] for n in (1, 2, 3, 4)]
    pn.qb = ['30 460 188 96', '256 418 602 186']

    dx = Page('DX7', '', '', tag=False)   # laid out after the DB page of Dexed Plus: list, 3 x 16 patches, bar with random and heart
    pw.rrect(dx.d, (4, 4, 328, 624), CARD, EDGE, 1.2, 8)
    pw.rrect(dx.d, (336, 4, 1276, 624), CARD, EDGE, 1.2, 8)

    def small(param, stem, x, y, w, h, caption, size=15, **kw):
        dx.button(param, stem, x, y, w, h, caption, size, **kw)

    def text(param, x, y, w, h, size, colour=VAL, just='horizontallyCentred verticallyCentred'):
        dx.kids.append(pw.entry('text %d' % param, 'Label', ui.label_data('Value', colour, size, just), '%d %d %d %d' % (x, y, w, h), [('Data', 'Parameter %d' % param)]))
    for x, prev, nxt, page in ((14, P_LPREV, P_LNEXT, P_LPAGE), (346, P_PPREV, P_PNEXT, P_PPAGE)):
        small(prev, 'dxPrev%d' % prev, x, 10, 84, 42, ('<', '<'), 20)
        small(nxt, 'dxNext%d' % nxt, x + 220, 10, 84, 42, ('>', '>'), 20)
        pw.rrect(dx.d, (x + 92, 12, x + 212, 50), WELL, RIM, 1.2, 6)
        text(page, x + 92, 12, 120, 38, 18.0)
    pw.rrect(dx.d, (662, 9, 1268, 53), HOT, None, 1, 6)
    text(P_NOW, 680, 9, 270, 44, 24.0, 'ff' + INK[1:], 'left verticallyCentred')
    small(P_RANDOM, 'dxRandom', 958, 11, 148, 40, ('RANDOM', 'RANDOM'), 17)
    dx.heart(P_FAV, 1112, 11, 152, 40, 'FAVORI', 'FAVOURITE')
    for k, (fr, en) in enumerate((('DOSSIERS', 'FOLDERS'), ('BANQUES', 'BANKS'), ('SONS', 'SOUNDS'))):
        dx.choice(P_TAB, 'dxTab%d' % k, k, 3, 14 + k * 102, 58, 100, 32, fr, en, 14)
    text(P_INFO, 350, 58, 300, 32, 17.0, 'ff' + INK[1:], 'left verticallyCentred')
    pw.rrect(dx.d, (662, 62, 874, 86), HOT, None, 1, 12)
    pw.text(dx.d, (768, 74), tr('COMPATIBLE BAUD GIRL', 'BAUD GIRL COMPATIBLE'), 13, 'bold', INK, 'mm')
    small(P_SCAN, 'dxScan', 884, 58, 122, 32, ('...', tr('DISQUES', 'DRIVES')), 14, words=('DISQUES', 'DRIVES'))
    small(P_RESEND, 'dxSend', 1012, 58, 122, 32, ('...', tr('RENVOYER', 'SEND')), 14, words=('RENVOYER', 'SEND'))
    small(P_KEYS, 'dxKeys', 1140, 58, 128, 32, ('...', tr('CLAVIER', 'KEYBOARD')), 14, words=('CLAVIER', 'KEYBOARD'))
    for i in range(16):
        dx.touch_row(P_ROW + i, 'dxRow', 12, 95 + i * 32, 308, 30, 17.0)
    for i in range(48):
        dx.touch_row(P_CELL + i, 'dxCell', 344 + (i // 16) * 310, 95 + (i % 16) * 32, 306, 30, 17.0)
    pw.text(dx.d, (806, 615), tr('Pour garder le patch : laisser le doigt sur SAVE, sur le FM-1. Changer de preset l\'annule.',
                                 'To keep the patch: hold SAVE on the FM-1. Changing preset drops it.'), 12, 'medium', SUB, 'mm')
    dx.keyboard()
    dx.params = [P_LKNOB, P_PKNOB]
    dx.qb = ['4 4 324 620', '336 4 940 620']

    st = Page('SETUP', tr('CONNEXION', 'CONNECTION'), tr('FM-1 Control 0.5.0 · firmware FM-1+VA · projet indépendant', 'FM-1 Control 0.5.0 · FM-1+VA firmware · independent project'))
    pw.rrect(st.d, (16, 48, 1264, 308), CARD, EDGE, 1.2, 10)
    for i, (prm, name) in enumerate([(P_STATUS, tr('ÉTAT', 'STATUS')), (P_AUDIO, tr('AUDIO USB', 'USB AUDIO')), (P_DEVICE, tr('APPAREIL', 'DEVICE')), (P_OUT, tr('VERS LE FM-1', 'TO THE FM-1')), (P_IN, tr('DU FM-1', 'FROM THE FM-1'))]):
        yy = 54 + i * 49
        pw.text(st.d, (36, yy + 24), name, 16, 'bold', SUB, 'lm')
        st.kids.append(pw.entry('row %d' % prm, 'Label', ui.label_data('Value', VAL if prm == 0 else 'ff' + INK[1:], 27.0 if prm == 0 else 20.0,
                                'left verticallyCentred'), '210 %d %d 48' % (yy, 830 if i < 2 else 1040), [('Data', 'Parameter %d' % prm)]))
    st.language(1064, 62, 184, 60)
    pw.rrect(st.d, (16, 320, 636, 612), CARD, EDGE, 1.2, 10)
    pw.text(st.d, (36, 346), tr('RÉGLAGES DU PLUGIN', 'PLUGIN SETTINGS'), 17, 'bold', HEAD, 'lm')
    for prm, name, x, y, w in ((P_CARD, 'CARD', 36, 396, 400), (P_MIDI, 'MIDI CH', 36, 506, 190), (P_FX, 'FX CH', 246, 506, 190),
                                (P_LEVEL, tr('NIVEAU AUDIO', 'AUDIO LEVEL'), 460, 506, 156)):
        pw.text(st.d, (x, y - 14), name, 15, 'bold', INK, 'lm')
        typ = 'fmField%d' % w
        field_img(w, 60).save(OUT / ('field-%d.png' % w))
        if typ not in dict(st.defs):
            st.defs.append((typ, ui.component_definition(ui.control_actions('knob overlay'), [
                image('field-%d.png' % w, '0 0 %d 60' % w), pw.focus(w, 60),
                pw.entry('value', 'Label', ui.label_data('Value', VAL, 23.0, 'left verticallyCentred'), '16 0 %d 60' % (w - 24))], '0')))
        st.kids.append(pw.entry('p%d' % prm, typ, data_handle(), '%d %d %d 60' % (x, y, w), [('Data', 'Parameter %d' % prm)], 'Yes', None, 'Hide'))
    pw.text(st.d, (460, 382), 'NOTES', 15, 'bold', INK, 'lm')
    st.button(P_NOTES, 'fmNotes', 460, 396, 156, 60, ('ON', 'OFF'), 20, True)
    pw.rrect(st.d, (644, 320, 1264, 612), CARD, EDGE, 1.2, 10)
    pw.text(st.d, (664, 346), tr('SUR LE FM-1 (GLO)', 'ON THE FM-1 (GLO)'), 17, 'bold', HEAD, 'lm')
    for i, (a, b) in enumerate([(tr('Send CC : On', 'Send CC: On'), tr('ses boutons font bouger ceux du plugin', 'its controls move the plugin\'s')),
                                (tr('Send Prog Chg : On', 'Send Prog Chg: On'), tr('le numéro de preset suit aussi', 'the preset number follows too')),
                                (tr('MIDI Channel : All, FX Channel : 2', 'MIDI Channel: All, FX Channel: 2'), tr('réglages d\'usine, à garder', 'factory settings, keep them'))]):
        pw.text(st.d, (664, 390 + i * 58), a, 18, 'bold', INK, 'lm')
        pw.text(st.d, (664, 414 + i * 58), b, 16, 'medium', SUB, 'lm')
    pw.text(st.d, (664, 582), tr('Le son du FM-1 arrive par l\'USB sur cette piste MPC.', 'The FM-1\'s sound comes over USB onto this MPC track.'), 16, 'medium', INK, 'lm')
    st.params = [P_CARD, P_MIDI, P_FX, P_LEVEL]
    st.qb = ['30 390 592 182']
    return [va, fm, f1, f2, pn, dx, st]


def build():
    OUT.mkdir(parents=True, exist_ok=True)
    for f in OUT.iterdir():
        f.unlink()
    global LANG
    LANG = 1
    english = pages()
    LANG = 0
    pgs = pages()
    pw.strip(knob_frame, FRAMES, KN, KN, OUT / 'knob.png')
    field_img(176, 84).save(OUT / 'preset.png')
    defs = [('fmKnob', ui.component_definition(ui.control_actions('knob overlay'), [
                pw.focus(144, 144),
                pw.entry('knob', 'Knob', ui.knob_filmstrip_data('knob.png', FRAMES), '24 4 %d %d' % (KN, KN)),
                pw.entry('value', 'Label', ui.label_data('Value', VAL, 23.0, 'horizontallyCentred verticallyCentred'), '0 104 144 36')], '0')),
            ('fmPreset', ui.component_definition(ui.control_actions('knob overlay'), [
                image('preset.png', '0 0 176 84'), pw.focus(176, 84),
                pw.entry('value', 'Label', ui.label_data('Value', VAL, 46.0, 'horizontallyCentred verticallyCentred'), '0 0 176 84')], '0')),
            ('knob overlay', ui.overlay_component('KnobOverlay', ui.knob_overlay_data(False), 'ff151515'))]
    tabs, maps = [], []
    for n, pg in enumerate(pgs):
        defs += [kv for kv in pg.defs if kv[0] not in dict(defs)]
        name = 'panel-%d.png' % n
        pw.finish(pg.im, W, H).convert('RGB').save(OUT / name)
        pw.finish(english[n].im, W, H).convert('RGB').save(OUT / ('panel-%d-en.png' % n))
        tabs.append(ui.obj(('version', 1), ('tabName', pg.name), ('fnKeyIndex', n), ('fnKeySubIndex', 0),
                           ('componentDefinition', ui.component_definition([], [image(name, '0 0 1280 628'),
                                image('panel-%d-en.png' % n, '0 0 1280 628', ['IndexedEnabling/1/2/Parameter %d' % P_LANG])] + pg.kids, 'ff' + BODY[1:])),
                           ('qlinkBoundsData', pg.qb)))
        maps.append(tab_map(n + 1, (pg.params + [-1] * 16)[:16]))
    info = ui.obj(('version', 1), ('type', 'CompleteDescription'))
    tui = ui.obj(('pageData', ui.obj(
        ('version', 1),
        ('componentDefinitions', ui.obj(('version', 2), ('importFiles', []),
                                        ('localComponentDefinitions', [ui.obj(('key', k), ('value', v)) for k, v in dict(defs).items()]))),
        ('replacementStrings', []), ('info', info), ('tabs', tabs))))
    ql = ui.obj(('version', 4), ('info', info), ('Screen Mode Q-Links', ui.obj(('version', 4), ('map', maps))),
                ('Program Mode Q-Links', column_qlinks(pgs[0].params)))
    (OUT / 'TUI.json').write_text(ui.dump_json(tui) + '\n')
    (OUT / 'Q-Links.json').write_text(ui.dump_json(ql) + '\n')


if __name__ == '__main__':
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--params', type=Path, required=True)
    ap.add_argument('--preview', type=Path, required=True)
    a = ap.parse_args()
    build()
    pw.SKINS = OUT
    a.preview.mkdir(parents=True, exist_ok=True)
    for lang, keys in (('fr-keys', 1), ('en-keys', 1), ('fr', 0), ('en', 0)):
        for f in pw.render_preview(json.loads(a.params.read_text()), a.preview, {P_LANG: float(lang[:2] == 'en'), P_KEYS: float(keys)}):
            if keys and 'dx7' not in f.name:
                f.unlink()
                continue
            f.replace(f.with_name(f.name.replace('prism-wave', 'fm1-' + lang).replace(' ', '-')))
