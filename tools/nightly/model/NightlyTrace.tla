------------------------- MODULE NightlyTrace -------------------------
Tiers == {
    <<FALSE, FALSE, 2>>,
    <<FALSE, TRUE, 1>>,
    <<TRUE, FALSE, 0>>,
    <<TRUE, TRUE, 0>>
}
Decisions == {
    <<FALSE, FALSE, FALSE, "wait">>,
    <<FALSE, FALSE, TRUE, "wait">>,
    <<FALSE, TRUE, FALSE, "stop">>,
    <<FALSE, TRUE, TRUE, "stop">>,
    <<TRUE, FALSE, FALSE, "wait">>,
    <<TRUE, FALSE, TRUE, "start">>,
    <<TRUE, TRUE, FALSE, "wait">>,
    <<TRUE, TRUE, TRUE, "wait">>
}
=======================================================================
