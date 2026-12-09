"""Race button icons, our own drawings. usage: python -I assets/touch/icons.py -> one SVG per icon (100x100, white)."""
import os, math
here = os.path.dirname(os.path.abspath(__file__))
car_top = '''<path d="M-13 -27 Q-12 -33 0 -34 Q12 -33 13 -27 L14.5 -8 L14.5 25 Q13.5 33 0 33 Q-13.5 33 -14.5 25 L-14.5 -8 Z"/>
<rect x="-19" y="-25" width="5.5" height="14" rx="2.2" transform="rotate(-24 -16 -18)"/><rect x="13.5" y="-25" width="5.5" height="14" rx="2.2" transform="rotate(-24 16 -18)"/>
<rect x="-19" y="12" width="5.5" height="15" rx="2.2"/><rect x="13.5" y="12" width="5.5" height="15" rx="2.2"/>
<rect x="-17" y="30" width="34" height="5" rx="2"/>
<g fill="#000"><path d="M-9.5 -10 Q0 -14.5 9.5 -10 L8 -2 Q0 -4 -8 -2 Z"/><path d="M-8 15 Q0 13.5 8 15 L9.2 21.5 Q0 24 -9.2 21.5 Z"/></g>'''
car_side = '''<path d="M-31 6 Q-31.5 -1 -25 -3 L-15 -5 Q-9 -13.5 -1 -14 L7 -14 Q13 -13.5 18 -6 L27 -4.5 Q31 -3.5 31 1 L31 6 Q31 8.5 28 8.5 L26.4 8.5 A7.9 7.9 0 0 0 10.6 8.5 L-10.6 8.5 A7.9 7.9 0 0 0 -26.4 8.5 L-28.5 8.5 Q-31 8.5 -31 6 Z"/>
<circle cx="-18.5" cy="9" r="5.7"/><circle cx="18.5" cy="9" r="5.7"/><path d="M-32 -9 L-24 -9 L-22 -3 L-27 -3 Z"/>
<path fill="#000" d="M-9.5 -5.6 Q-5 -10.6 0 -10.8 L0 -5.6 Z M3 -10.8 L6.6 -10.8 Q10.5 -10.3 13.5 -5.6 L3 -5.6 Z"/>'''
holes = ''.join('<circle cx="%.2f" cy="%.2f" r="2.5" fill="#000"/>' % (25.5 * math.cos(a), 25.5 * math.sin(a)) for a in [math.radians(20 + 30 * k) for k in range(12)])
nuts = ''.join('<circle cx="%.2f" cy="%.2f" r="2.1" fill="#000"/>' % (8.2 * math.cos(a), 8.2 * math.sin(a)) for a in [math.radians(-90 + 72 * k) for k in range(5)])
def arc(r, a0, a1, w):
    p = lambda a: '%.2f %.2f' % (r * math.cos(math.radians(a)), r * math.sin(math.radians(a)))
    return '<path d="M%s A%g %g 0 %d 1 %s" fill="none" stroke="#fff" stroke-width="%g"/>' % (p(a0), r, r, (a1 - a0) % 360 > 180, p(a1), w)
def head(r, a, s):  # arrow head at the end of a clockwise arc
    return '<path transform="rotate(%g) translate(%g 0)" d="M%g %g L%g %g L0 %g Z"/>' % (a, r, -s, 0, s, 0, s * 1.35)
icons = {
    'drift': '<g transform="translate(57 39) rotate(48)">%s</g><g fill="none" stroke="#fff" stroke-width="6" stroke-linecap="butt" stroke-dasharray="11 2.6"><path d="M29 45 C23 59 21 74 24 93"/><path d="M47 66 C41 74 40 83 41 94"/></g>' % car_top,
    'brake': '<g transform="translate(50 50)"><circle r="36"/>%s<circle r="17" fill="#000"/><circle r="14"/>%s<circle r="3.1" fill="#000"/><path d="M24 -37 A44 44 0 0 1 24 37 L16.5 25.5 A30.5 30.5 0 0 0 16.5 -25.5 Z" fill="#000" stroke="#000" stroke-width="8" stroke-linejoin="round"/><path d="M26 -34 A43 43 0 0 1 26 34 L18.5 24.5 A30.8 30.8 0 0 0 18.5 -24.5 Z" stroke="#fff" stroke-width="3" stroke-linejoin="round"/></g>' % (holes, nuts),
    'stunt': '<g transform="translate(48 64)"><g transform="rotate(164) scale(1.15)">%s</g></g><g transform="translate(50 56)">%s%s</g>' % (car_side, arc(42, 205, 312, 8), head(42, 310, 12)),
    'gas': '<g fill="none" stroke="#fff" stroke-width="12" stroke-linejoin="miter"><path d="M18 50 L50 20 L82 50"/><path d="M18 80 L50 50 L82 80"/></g>',
    'pause': '<rect x="27" y="22" width="16" height="56" rx="3"/><rect x="57" y="22" width="16" height="56" rx="3"/>',
    'left': '<g fill="none" stroke="#fff" stroke-width="13" stroke-linejoin="miter"><path d="M62 16 L28 50 L62 84"/></g>',
    'disc': '<circle cx="50" cy="50" r="48"/>',
    'ring': '<circle cx="50" cy="50" r="47" fill="none" stroke="#fff" stroke-width="2.4"/>',
    'rear': '<path d="M46 8 L54 8 L56 24 L44 24 Z"/><path d="M14 22 L86 22 Q95 22 94 31 L90 66 Q89 74 81 75 L66 78 Q50 80 34 78 L19 75 Q11 74 10 66 L6 31 Q5 22 14 22 Z"/><path fill="#000" d="M17 30 L83 30 Q87 30 86.500 34 L83.500 62 Q83 67 78 68 Q50 73 22 68 Q17 67 16.500 62 L13.500 34 Q13 30 17 30 Z"/><path d="M30 61 L30 50 Q30 47 33 46 L37 37 Q38 35 41 35 L59 35 Q62 35 63 37 L67 46 Q70 47 70 50 L70 61 Q70 63 68 63 L65 63 L65 66 L58 66 L58 63 L42 63 L42 66 L35 66 L35 63 L32 63 Q30 63 30 61 Z"/><path fill="#000" d="M41.500 39 L58.500 39 L61.500 46 L38.500 46 Z"/><circle cx="37.500" cy="54" r="3" fill="#000"/><circle cx="62.500" cy="54" r="3" fill="#000"/>',
    'reset': '<g transform="translate(50 54) scale(0.86)">%s</g><g transform="translate(50 50)">%s%s</g>' % (car_side, arc(42, -60, 235, 8), head(42, 233, 12)),
    'camera': '<path d="M36 22 L64 22 L69 33 L82 33 Q91 33 91 42 L91 74 Q91 83 82 83 L18 83 Q9 83 9 74 L9 42 Q9 33 18 33 L31 33 Z"/><circle cx="50" cy="57" r="20" fill="#000"/><circle cx="50" cy="57" r="14"/><circle cx="50" cy="57" r="6" fill="#000"/><circle cx="79" cy="44" r="3.5" fill="#000"/>',
    'horn': '<ellipse cx="17" cy="50" rx="15" ry="17"/><rect x="30" y="42" width="5" height="16" rx="2"/><path d="M37 44 Q56 43 68 20 Q70 17 73 18 L73 82 Q70 83 68 80 Q56 57 37 56 Z"/><g fill="none" stroke="#fff" stroke-width="7" stroke-linecap="round"><path d="M82 50 L95 50"/><path d="M81 35 L92 27"/><path d="M81 65 L92 73"/></g>',
    'lock': '<path d="M33 48 L33 32 A17 17 0 0 1 67 32 L67 48" fill="none" stroke="#fff" stroke-width="10"/><rect x="22" y="46" width="56" height="44" rx="8"/><path fill="#000" d="M50 59 A6 6 0 0 1 53 70.2 L54.5 78 L45.5 78 L47 70.2 A6 6 0 0 1 50 59 Z"/>',
    'unlock': '<path d="M67 48 L67 30 A15.5 15.5 0 0 1 98 30 L98 34" transform="translate(-8 0)" fill="none" stroke="#fff" stroke-width="10" stroke-linecap="round"/><g transform="translate(-10 0)"><rect x="22" y="46" width="56" height="44" rx="8"/><path fill="#000" d="M50 59 A6 6 0 0 1 53 70.2 L54.5 78 L45.5 78 L47 70.2 A6 6 0 0 1 50 59 Z"/></g>',
    # auto steer: a steering wheel with an "A" cut in the hub (the atlas cell is drawn by the same shapes in PIL)
    'auto': '<circle cx="50" cy="50" r="42"/><circle cx="50" cy="50" r="33" fill="#000"/><rect x="14" y="45.5" width="72" height="9"/><rect x="45.5" y="50" width="9" height="36"/><circle cx="50" cy="50" r="19"/><path fill="#000" d="M50 37 L62 63 L55.5 63 L53 57 L47 57 L44.5 63 L38 63 Z"/><path d="M50 46.5 L52 52 L48 52 Z"/>',
    'back': '<path d="M44 20 L14 47 L44 74 L44 57 Q70 55 84 78 Q80 39 44 37 Z"/>',
}
if __name__ == '__main__':
    for n, b in icons.items():
        # black inside an icon means cut out: use the picture as a mask
        open(os.path.join(here, n + '.svg'), 'w').write('<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100"><mask id="m" maskUnits="userSpaceOnUse" x="0" y="0" width="100" height="100"><g fill="#fff">%s</g></mask><rect width="100" height="100" fill="#fff" mask="url(#m)"/></svg>' % b)
