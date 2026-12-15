------------------------------ MODULE MCTouchPan ------------------------------
\* TouchPan.tla with two fingers and a mouse: enough for a second finger during a pan and a catch, and for a mouse's
\* press among them.
EXTENDS TouchPan

MCFingers == {1, 2}
MCOthers == {9}
=============================================================================
