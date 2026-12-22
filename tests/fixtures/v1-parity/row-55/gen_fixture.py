#!/usr/bin/env python3
"""Regenerates entries.tsv and synced-transcript-pre-at-ms.hex for PORTS row 55.

put_entry below is a line-for-line transcription of v1's src/store/store.cpp:18-58 at main 01058c7a (the same at v1.0.80)
(the at_ms tail added by aa0bcece4); the codec is src/store/codec.cpp (little-endian, strings and
byte runs are a u32 length then the bytes). Synthetic data only. Run: python3 -I gen_fixture.py <dir>
"""
import struct
import sys

T0 = 1796600000123  # synthetic wall-clock ms
T1 = 1796600000456


def u8(v): return struct.pack('<B', v)
def u32(v): return struct.pack('<I', v)
def u64(v): return struct.pack('<Q', v)
def s(v): b = v.encode(); return u32(len(b)) + b


def put_entry(e):
    f = u8(e['kind']) + u8(1 if e['closed'] else 0) + s(e['text'])
    timed = e['at_ms'] != 0
    k = e['kind']
    if e['account_email_end'] or e['detail_start'] or e['answer'] or e['compaction'] or (timed and k == 2):
        f += u32(e['account_email_end'])
        if e['detail_start'] or e['answer'] or e['compaction'] or timed: f += u32(e['detail_start'])
        if e['answer'] or e['compaction'] or timed: f += u8(1 if e['answer'] else 0)
        if e['compaction'] or timed: f += u8(1 if e['compaction'] else 0)
        if timed: f += u64(e['at_ms'])
    elif k == 5 and (e['bus_prompt'] or e['peer'] or timed):
        f += s(e['bus_prompt'])
        if e['peer'] or timed: f += u8(1 if e['peer'] else 0)
        if timed: f += u64(e['at_ms'])
    elif k == 1 and (e['continues'] or e['peer'] or timed):
        f += u8(1 if e['continues'] else 0)
        if e['peer'] or timed: f += u8(1 if e['peer'] else 0)
        if timed: f += u64(e['at_ms'])
    elif k == 3 and (e['peer'] or timed):
        f += u8(1 if e['peer'] else 0)
        if timed: f += u64(e['at_ms'])
    elif k == 0 and timed:
        f += u64(e['at_ms'])
    return f


def get_at_ms(e):
    # v1 get_entry (store.cpp:82-85): kinds 0..3 and 5 read a trailing u64; kind 4 never carries one,
    # so an at_ms set on a kind-4 entry is not written and reads back 0.
    return e['at_ms'] if e['kind'] in (0, 1, 2, 3, 5) else 0


def E(name, kind, text, at_ms=0, closed=True, email_end=0, detail=0, answer=False, continues=False,
      peer=False, compaction=False, bus=''):
    return dict(name=name, kind=kind, closed=closed, text=text, account_email_end=email_end,
                detail_start=detail, answer=answer, continues=continues, peer=peer,
                compaction=compaction, bus_prompt=bus, at_ms=at_ms)


# Order matters: the test appends these, in this order, to one v1 session, and checks that the
# timed ones read back in the order stored (the /merge ordering this row exists for).
CASES = [
    E('person_timed', 0, 'hello from the person', T0),
    E('ai_timed', 1, 'an AI reply', T1),
    E('person_untimed', 0, 'an entry from before 1.0.59'),
    E('ai_continues_untimed', 1, 'goes on the block above', continues=True),
    E('ai_continues_peer_timed', 1, 'peer talk, continued', T1 + 1, continues=True, peer=True),
    E('ai_open_timed', 1, 'still streaming', T1 + 2, closed=False),
    E('notice_timed', 2, 'a plain notice', T1 + 3),
    E('notice_compaction_untimed', 2, 'context compacted', compaction=True),
    E('notice_answer_email_timed', 2, 'ada@example.invalid signed in', T1 + 4, email_end=19, answer=True),
    E('notice_detail_timed', 2, 'refused. detail here', T1 + 5, detail=9),
    E('tool_timed', 3, 'Read notes.txt', T1 + 6),
    E('tool_peer_untimed', 3, 'Bash ls', peer=True),
    E('bus_timed', 5, 'nexus bus: from wren', T1 + 7),
    E('bus_envelope_peer_timed', 5, 'nexus bus: from wren', T1 + 8, peer=True, bus='<envelope id=1/>'),
    E('bus_envelope_untimed', 5, 'nexus bus: from moss', bus='<envelope id=2/>'),
    E('cleared_with_at_ms_set', 4, '', T1 + 9),
]

COLS = ['name', 'kind', 'closed', 'text', 'account_email_end', 'detail_start', 'answer', 'continues', 'peer',
        'compaction', 'bus_prompt', 'at_ms_written', 'at_ms_read', 'frame_hex']


def b(v): return '1' if v else '0'


def synced_pre_at_ms():
    # v2's own session_transcript record as written at 2542e007f (app/sync/session_cursor.cpp:1276-1294),
    # version byte 1, two sealed entries: what a store from before an at_ms port holds.
    out = u8(1) + u64(7) + u64(0) + u32(2)
    for seq, turn, kind, flags, text in [(1, 100, 1, 1, 'first sealed reply'), (2, 100, 2, 1, '/usage: 12k tokens')]:
        out += u64(seq) + u64(turn) + u8(kind) + u8(flags) + s(text)
    return out.hex()


def main(d):
    rows = ['\t'.join(COLS)]
    for e in CASES:
        rows.append('\t'.join([e['name'], str(e['kind']), b(e['closed']), e['text'], str(e['account_email_end']),
                               str(e['detail_start']), b(e['answer']), b(e['continues']), b(e['peer']),
                               b(e['compaction']), e['bus_prompt'], str(e['at_ms']), str(get_at_ms(e)),
                               put_entry(e).hex()]))
    with open(d + '/entries.tsv', 'w') as f:
        f.write('\n'.join(rows) + '\n')
    with open(d + '/synced-transcript-pre-at-ms.hex', 'w') as f:
        f.write(synced_pre_at_ms() + '\n')


if __name__ == '__main__':
    main(sys.argv[1])
