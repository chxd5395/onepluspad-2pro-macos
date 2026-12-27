#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Generate the immutable panel description, HiDPI render limits and SMMU window size.

A capability [display.panel] does not state is left out of the header: the code that needs it does not compile for that board."""
import json
from pathlib import Path
import sys
import tomllib


def packets(name, commands):
    """DCS writes, each a length byte, then the DCS command and its parameters."""
    return [f'constexpr uint8_t {name}[] = {{',
            *('  ' + ', '.join(f'{b:#04x}' for b in [len(c), *c]) + ',' for c in commands), '};']


def cold_start(panel):
    """The supplies, reset and on-commands of a panel the driver itself starts from no power."""
    power, on = panel['power'], panel['on_commands']
    return [
        f'constexpr char kPanelVddio[] = {json.dumps(power["vddio"])};',
        f'constexpr unsigned kPanelVspGpio = {power["vsp_gpio"]}, kPanelVsnGpio = {power["vsn_gpio"]}, '
        f'kPanelResetGpio = {power["reset_gpio"]};',
        *(f'constexpr uint32_t {name}[3] = {{' + ', '.join(map(str, power[key])) + '};' for name, key in (
            ('kPanelOnMs', 'on_ms'), ('kPanelResetMs', 'reset_ms'), ('kPanelOffMs', 'off_ms'))),
        f'constexpr uint32_t kPanelDisplayOnMs = {power["display_on_ms"]}u;',
        '// The on-commands: each a length byte, then the DCS command and its parameters.',
        f'constexpr unsigned kPanelOnCount = {len(on)};', *packets('kPanelOn', on)]


def command_mode(panel):
    """What a command-mode panel is told over DCS: which panel answers, its refresh rate and its brightness."""
    brightness = panel['brightness']
    points = brightness['nits']
    if points != sorted(points) or points[-1][0] != brightness['max'] or not points[0][0] < brightness['default'] < brightness['max']:
        raise ValueError('[display.panel.brightness]: nits rise with the level and end at max; default lies between')
    modes = panel['modes']
    return [
        'struct Identity { uint8_t reg, value; };',
        'constexpr Identity kPanelIdentity[] = {' + ', '.join(f'{{{reg:#04x}, {value:#04x}}}' for reg, value in panel['identity']) + '};',
        '// The DCS writes that take the panel to each of kModes, sent as one transaction.',
        *(line for i, mode in enumerate(modes) for line in packets(f'kModeSwitch{i}', mode['switch'])),
        'struct ModeSwitch { const uint8_t *commands; unsigned count; };',
        'constexpr ModeSwitch kModeSwitch[] = {'
        + ', '.join(f'{{kModeSwitch{i}, {len(mode["switch"])}}}' for i, mode in enumerate(modes)) + '};',
        f'constexpr uint8_t kBrightnessCommand = {brightness["command"]:#04x};',
        f'constexpr uint32_t kBrightnessDefault = {brightness["default"]}u;',
        '// Luminance in 16.16 nits.', 'struct Luminance { uint32_t level, nits; };', 'constexpr Luminance kLuminance[] = {',
        *(f'  {{{level}u, {round(nits * 65536)}u}},' for level, nits in points), '};']


def external(display, links):
    """The mixers of a picture on the DisplayPort output: the even one of a pair, then its neighbour when one is too few."""
    out = display.get('external')
    lines = [f'#define SM8750_DPU_EXTERNAL {int(out is not None)}']
    if out is None:
        return lines + ['namespace sm8750dpu { constexpr bool kExternal = false; }']
    first, second = out['mixers']
    if first % 2 or second != first + 1 or not 2 * links <= first <= 6:
        raise ValueError('[display.external]: mixers are a pair (4 and 5, say) the panel does not use')
    return lines + [f'namespace sm8750dpu {{ constexpr bool kExternal = true; constexpr unsigned kExternalMixer = {first}; }}']


def generate(board):
    cfg = tomllib.loads(board.read_text())
    display = cfg['display']
    panel = display['panel']
    links = panel['links']
    dsc = panel['dsc']
    power = panel['power']
    command = {'video': False, 'command': True}[panel['mode']]
    hidpi = display['hidpi']
    gop = tomllib.loads(board.with_name('gop.toml').read_text())['arm-io']['gop-display']
    geometry = gop['u32']
    memory = gop['u64']

    backing = [(2 * w, 2 * h) for w, h in hidpi['logical_sizes']]
    max_render_w = (max(w for w, _ in backing) + 127) & ~127
    max_render_h = (max(h for _, h in backing) + 127) & ~127

    # Four trailing guard pages plus one page of base-offset slack, rounded to a power-of-two >= 32 MiB.
    needed_bytes = max_render_w * max_render_h * 4 + 5 * 4096
    slot_bytes = 32 << 20
    while slot_bytes < needed_bytes:
        slot_bytes <<= 1

    product_id = int(hidpi['product_id'])
    builtin_ascii = ('A' + str(product_id)).encode('ascii')
    if len(builtin_ascii) > 8:
        raise ValueError(f'Built-in ProductID {builtin_ascii!r} exceeds 64 bits')
    builtin_product_id = int.from_bytes(builtin_ascii, 'little')

    lines = ['// SPDX-License-Identifier: BSD-2-Clause-Patent', '#pragma once',
             '#include <stdint.h>', f'#define ERHAI_DPU_PANEL_NAME {json.dumps(panel["model"])}',
             f'#define SM8750_DPU_COMMAND_PANEL {int(command)}', *external(display, links), 'namespace sm8750dpu {']
    lines.append(f'constexpr unsigned kPanelLinks = {links};')
    lines.append(f'constexpr bool kPanelCommand = {"true" if command else "false"};')
    for name, field in [('kPanelWidth', 'width'), ('kPanelHeight', 'height'), ('kSplashStride', 'stride')]:
        lines.append(f'constexpr uint32_t {name} = {geometry["framebuffer-" + field]};')
    for name, field in [('kSplash', 'base'), ('kSplashBytes', 'size')]:
        lines.append(f'constexpr uint64_t {name} = {memory["framebuffer-" + field]:#x}ULL;')
    # IOMFB DisplayAttributes encodes each CIE xy coordinate in unsigned 16.16.
    for name in ('Red', 'Green', 'Blue', 'White'):
        x, y = panel['chromaticity'][name.lower()]
        lines.append(f'constexpr uint32_t kPanel{name}X = {round(x * 65536)}u;')
        lines.append(f'constexpr uint32_t kPanel{name}Y = {round(y * 65536)}u;')
    lines += [
        f'constexpr uint32_t kRenderMaxWidth = {max_render_w}u;',
        f'constexpr uint32_t kRenderMaxHeight = {max_render_h}u;',
        f'constexpr uint32_t kSmmuSlotBytes = {slot_bytes:#x}u;',
        f'constexpr uint32_t kProductId = {product_id:#x}u;',
        f'constexpr uint64_t kBuiltinProductId = {builtin_product_id:#x}ULL;',
        f'constexpr char kProductName[] = {json.dumps(cfg["adt"]["product"]["string"]["product-name"])};',
        f'constexpr uint32_t kDscMinor = {dsc["version"][1]}u;',
        f'constexpr uint32_t kDscBpc = {dsc["bpc"]}u;',
        f'constexpr uint32_t kDscBpp = {dsc["bpp"]}u;',
        f'constexpr uint32_t kSliceWidth = {dsc["slice"][0]}u;',
        f'constexpr uint32_t kSliceHeight = {dsc["slice"][1]}u;',
        f'constexpr uint32_t kSlicesPerLink = {dsc["slices_per_link"]}u;',
        f'constexpr bool kDscBlockPrediction = {"true" if dsc["block_prediction"] else "false"};',
        *(f'constexpr uint32_t {name} = {power[key]}u;' for name, key in (
            ('kPanelSleepOutMs', 'sleep_out_ms'), ('kPanelDisplayOffMs', 'display_off_ms'), ('kPanelSleepInMs', 'sleep_in_ms'))),
        'struct Mode { unsigned hz, hfp, hsync, hbp, vfp, vsync, vbp; };',
        'constexpr Mode kModes[] = {',
    ]
    for mode in panel['modes']:
        hfp, hsync, hbp = mode['horizontal_per_link']
        row = (mode['hz'], links * hfp, links * hsync, links * hbp, *mode['vertical'])
        lines.append('  {' + ', '.join(map(str, row)) + '},')
    lines += ['};', *(command_mode(panel) if command else cold_start(panel))]
    return '\n'.join([*lines, '} // namespace sm8750dpu', ''])


if __name__ == '__main__':
    Path(sys.argv[2]).write_text(generate(Path(sys.argv[1])))
