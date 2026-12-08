---------------------------- MODULE CoreLinkLayout ----------------------------
(* The link's sequence layout (core/link/link.h): below the direction bit, a packet's sequence is its sender's
 * epoch in the high bits and a counter from 1 in the low CBits. The code's own arithmetic, at whatever width the
 * configuration gives: CoreLinkEpoch.tla runs it at 2 bits, and the code's walk (link_epoch_walk.cpp) runs the
 * real Session at the same 2 bits (SessionOptions::counter_bits), so the trace is checked with these operators. *)
EXTENDS Integers

CONSTANT CBits

MaxCtr == 2^CBits - 1
EpochOf(seq) == seq \div 2^CBits
CtrOf(seq) == seq % 2^CBits
SeqOf(e, c) == e * 2^CBits + c
=============================================================================
