#!/usr/bin/env python3
"""Split a GNU ld map file's flash and RAM use into categories (core, Wi-Fi, TLS, WebSocket, JSON, C++ runtime,
ours). Usage: mapsplit.py <file.map> [--board esp32|esp8266|rp2040] [--debug CATEGORY].
Each input section line of the memory map is attributed to one category from its archive/object path and, for
header-only ArduinoJson code compiled into our objects, from the section's (mangled) name."""
import re, sys, collections

def classify(path, sec):
    p = path.replace('\\', '/').lower()
    if '.str1.' in sec or sec.endswith('.str1.1') or sec.endswith('.str1.4'):
        return 'strings'
    if 'arduinojson' in sec.lower():
        return 'json'
    if '/libraries/websockets/' in p:
        return 'websocket'
    if '/libraries/wt-edge-compact/' in p or '/libraries/agentruntimeedge/' in p or '/sketch/' in p:
        return 'ours'
    if re.search(r'libstdc\+\+|libsupc\+\+', p):
        return 'c++ runtime'
    lib = p.rsplit('/', 1)[-1]
    if re.search(r'mbed|bearssl|networkclientsecure|wificlientsecure|esp-tls|esp_tls|crt_bundle|libssl|x509|axtls', p):
        return 'tls'
    if re.search(r'(core|libpico|libpico_cyw43\w*)\.a\((memp|mem|tcp_in|tcp_out|tcp|dns|ip4\w*|ip|etharp|pbuf|udp|dhcp\w*|netif\w*|inet_chksum|timeouts|raw|igmp|ethernet|sys_arch|lwip\w*|async_context\w*|cyw43\w*|def|init|stats|altcp\w*|acd|wifi\w*|lwipintf\w*|lwipethernet\w*)\.(c|cpp)\.o\)', p):
        return 'wifi'
    if re.search(r'net80211|libpp\.a|libpp\b|wpa|lwip|libphy|libesp_wifi|coexist|esp_netif|/libraries/wifi/|/libraries/network/|esp8266wifi|cyw43|libmesh|libsmartconfig|libespnow|libwapi|libcore\.a\(.*wifi|dhcp|tcpip|libnet|librtc|esp_phy|libbtdm|esp_coex|libwpa|esp_event|libpico_cyw43|libpico_lwip|lwip2|libbluetooth', p):
        return 'wifi'
    return 'core'

def section_kind(board, out):
    o = out
    if board == 'esp32':
        if o in ('.flash.text',): return 'flash_code'
        if o in ('.flash.rodata', '.flash.appdesc', '.eh_frame', '.flash.tdata', '.flash.rodata_noload'): return 'flash_rodata'
        if o.startswith('.iram0') or o == '.iram0.vectors': return 'iram'
        if o in ('.dram0.data',): return 'ram_data'
        if o in ('.dram0.bss', '.noinit'): return 'ram_bss'
        return None
    if board == 'esp8266':
        if o == '.irom0.text': return 'flash_code'
        if o in ('.text', '.text1') : return 'iram'
        if o in ('.data',): return 'ram_data'
        if o in ('.rodata',): return 'ram_rodata'
        if o in ('.bss', '.noinit'): return 'ram_bss'
        return None
    if board == 'rp2040':
        if o in ('.text', '.boot2', '.ota', '.partition', '.ARM.extab', '.ARM.exidx', '.flash_begin', '.flash_end', '.binary_info_header'): return 'flash_code'
        if o in ('.rodata', '.binary_info'): return 'flash_rodata'
        if o in ('.data', '.ram_vector_table', '.uninitialized_data'): return 'ram_data'
        if o in ('.bss', '.heap_dummy', '.scratch_x', '.scratch_y'): return 'ram_bss'
        return None
    return None

def main():
    path = sys.argv[1]
    board = 'esp32'
    if '--board' in sys.argv: board = sys.argv[sys.argv.index('--board') + 1]
    debug = sys.argv[sys.argv.index('--debug') + 1] if '--debug' in sys.argv else None
    lines = open(path, encoding='utf-8', errors='replace').read().split('\n')
    try:
        start = next(i for i, l in enumerate(lines) if l.startswith('Linker script and memory map'))
    except StopIteration:
        start = 0
    tot = collections.defaultdict(lambda: collections.defaultdict(int))
    dbg = collections.Counter()
    out = None
    pending = None
    rx_out = re.compile(r'^(\.[\w.$]+)\s+0x[0-9a-f]+\s+0x[0-9a-f]+')
    rx_out_only = re.compile(r'^(\.[\w.$]+)\s*$')
    rx_in = re.compile(r'^ (\S+)\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)\s+(.+)$')
    rx_in_name = re.compile(r'^ (\S+)\s*$')
    rx_in_rest = re.compile(r'^\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)\s+(.+)$')
    for l in lines[start:]:
        m = rx_out.match(l) or rx_out_only.match(l)
        if m and not l.startswith(' '):
            out = m.group(1); pending = None; continue
        if out is None: continue
        m = rx_in.match(l)
        if m:
            sec, addr, size, f = m.group(1), int(m.group(2), 16), int(m.group(3), 16), m.group(4)
        else:
            m = rx_in_name.match(l)
            if m and not l.strip().startswith('0x') and not l.strip().startswith('*'):
                pending = m.group(1); continue
            m = rx_in_rest.match(l)
            if m and pending:
                sec, addr, size, f = pending, int(m.group(1), 16), int(m.group(2), 16), m.group(3)
                pending = None
            else:
                continue
        if size == 0 or addr == 0: continue
        if 'load address' in f: continue
        kind = section_kind(board, out)
        if not kind: continue
        cat = classify(f, sec)
        tot[cat][kind] += size
        if debug and cat == debug:
            key = f.replace('\\', '/').split('/')[-1]
            dbg[key] += size
    kinds = ['flash_code', 'flash_rodata', 'iram', 'ram_data', 'ram_rodata', 'ram_bss']
    cats = ['core', 'wifi', 'tls', 'websocket', 'json', 'c++ runtime', 'ours', 'strings']
    print('%-12s' % 'category' + ''.join('%13s' % k for k in kinds) + '%10s %10s' % ('flash', 'ram'))
    T = collections.defaultdict(int)
    for c in cats:
        r = tot[c]
        flash = r['flash_code'] + r['flash_rodata'] + r['iram'] + r['ram_data'] + (r['ram_rodata'] if board == 'esp8266' else 0)
        ram = r['ram_data'] + r['ram_bss'] + r['ram_rodata']
        for k in kinds: T[k] += r[k]
        T['flash'] += flash; T['ram'] += ram
        print('%-12s' % c + ''.join('%13d' % r[k] for k in kinds) + '%10d %10d' % (flash, ram))
    print('%-12s' % 'total' + ''.join('%13d' % T[k] for k in kinds) + '%10d %10d' % (T['flash'], T['ram']))
    if debug:
        for k, v in dbg.most_common(40): print('  %8d %s' % (v, k))

main()
