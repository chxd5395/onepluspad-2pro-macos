#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile the board's PMIC GLINK battery and USB-C observer."""
import json
from pathlib import Path
import re
import runpy
import sys
import tomllib

# The fields of ChargeBoard.h, in order; board.toml has them in snake case.
CELL = ('series', 'capacity_mah', 'temp_bounds', 'fv_mv', 'full_mv', 'recharge_mv', 'full_ma', 'full_count',
        'unqualified_fv_mv', 'unqualified_full_mv', 'unqualified_recharge_mv', 'unqualified_ma', 'overvoltage_mv',
        'aged_cycles', 'aged_drop_mv', 'ffc_temp_bounds', 'ffc_skip_mv', 'ffc_fv_mv', 'ffc_ma', 'ffc_full_mv', 'ffc_full_ma')
WIRED = ('gear_mv', 'gear_drop_mv', 'fcc_ma')


def literal(value):
    return '{' + ', '.join(map(literal, value)) + '}' if isinstance(value, list) else str(value)


def constant(kind, name, table, fields):
    rows = [f'    .{re.sub("_(.)", lambda m: m[1].upper(), field)} = {literal(table[field])},' for field in fields]
    return [f'constexpr {kind} {name} = {{', *rows, '};']


def write_board_header(board_toml, output):
    board = tomllib.loads(board_toml.read_text())['power']
    if board['battery_layout'] != 'oplus' or not 1 <= board['ucsi_connector'] <= 127:
        raise ValueError('Unsupported battery layout or UCSI connector')
    gauge = board.get('gauge')
    if gauge and len(gauge['pins']) != 2:
        raise ValueError('[power.gauge] pins must be SDA and SCL')
    output.write_text('\n'.join([
        '// SPDX-License-Identifier: BSD-2-Clause-Patent',
        '// Generated from board.toml [power].',
        '#pragma once',
        '#include "ChargeBoard.h"',
        f'#define ERHAI_PMIC_CHANNEL {json.dumps(board["glink_channel"])}',
        f'#define ERHAI_UCSI_CONNECTOR {board["ucsi_connector"]}',
        f'#define ERHAI_FIXED_PD_MV {board["fixed_pd_mv"]}',
        f'#define ERHAI_PD_INPUT_MAX_UA {board["fixed_pd_max_input_ua"]}',
        f'#define ERHAI_PUMP_SOURCE_5V_UA {board["pump_source_5v_input_ua"]}',
        f'#define ERHAI_OTG_BOOST_MA {board["otg_boost_ma"]}',
        # ErhaiPower needs them; the charge model's host tests build from board files without them.
        *([f'#define ERHAI_GAUGE_TLMM {gauge["tlmm"]:#x}ULL',
           f'#define ERHAI_GAUGE_PINS {{{gauge["pins"][0]}, {gauge["pins"][1]}}}'] if gauge else []),
        'namespace erhaipower {',
        *constant('CellData', 'kCell', board['cell'], CELL),
        *(constant('WiredData', 'kWired', board['wired'], WIRED) if 'wired' in board else []),
        '}', '']))
    return board


def main():
    if len(sys.argv) == 4 and sys.argv[1] == '--header':
        write_board_header(Path(sys.argv[2]), Path(sys.argv[3]))
        return
    work = Path('/build/power')
    work.mkdir(exist_ok=True)
    here = Path(__file__).resolve().parent
    drivers = runpy.run_path('/project/tools/build-support/drivers.py')
    board = write_board_header(drivers['BOARD']['TOML'], work / 'ErhaiPowerBoard.h')
    # BatteryLimit.h: by the pumps' charge curves, or by the stock table of a board that charges through the PMIC alone.
    limit = drivers['BOARD']['DRIVERS'] / 'charge' if 'pump' in board else here / 'wired'
    drivers['compile_driver'](
        'ErhaiPower',
        [here / 'ErhaiPower.cpp', here / 'AppleSMCBridge.cpp', here / 'PowerSource.cpp', here / 'protocol/BatteryBattmgr.c'],
        [here, here / 'protocol', work, here / 'Sm8750Power', limit, here.parents[1] / 'common/tlmm', drivers['INCLUDE']],
        ['U:TARGET_OS_OSX', 'TARGET_OS_OSX=1'], descriptor=here / 'ErhaiPower.json')


if __name__ == '__main__':
    main()
