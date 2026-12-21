--------------------------- MODULE GameViewsReload ---------------------------
EXTENDS Naturals, FiniteSets

CONSTANT Fault
ASSUME Fault \in {"none", "UntestedLive", "DropLastGood", "LockedBypass", "TornUiState"}

Keys == {"k1", "k2"}
Gens == {1, 2}
Palettes == {"dark", "high_contrast"}

VARIABLES
    liveGen,
    lastGoodGen,
    liveTested,
    liveKeys,
    ephemeralKeys,
    lockedIntact,
    layerPalette,
    readerBundleGen,
    readerThemeGen

vars == <<liveGen, lastGoodGen, liveTested, liveKeys, ephemeralKeys,
          lockedIntact, layerPalette, readerBundleGen, readerThemeGen>>

TypeOK ==
    /\ liveGen \in Gens
    /\ lastGoodGen \in Gens
    /\ liveTested \in BOOLEAN
    /\ liveKeys \subseteq Keys
    /\ ephemeralKeys \subseteq Keys
    /\ lockedIntact \in BOOLEAN
    /\ layerPalette \in Palettes
    /\ readerBundleGen \in Gens
    /\ readerThemeGen \in Gens

Init ==
    /\ liveGen = 1
    /\ lastGoodGen = 1
    /\ liveTested = TRUE
    /\ liveKeys = {"k1", "k2"}
    /\ ephemeralKeys = {}
    /\ lockedIntact = TRUE
    /\ layerPalette = "dark"
    /\ readerBundleGen = 1
    /\ readerThemeGen = 1

AddEphemeral(k) ==
    /\ k \in liveKeys
    /\ ephemeralKeys' = ephemeralKeys \union {k}
    /\ UNCHANGED <<liveGen, lastGoodGen, liveTested, liveKeys, lockedIntact,
                 layerPalette, readerBundleGen, readerThemeGen>>

CleanSwap(nextGen, nextKeys) ==
    /\ nextGen \in Gens
    /\ nextGen # liveGen
    /\ nextKeys \subseteq Keys
    /\ nextKeys # {}
    /\ liveGen' = nextGen
    /\ lastGoodGen' = nextGen
    /\ liveTested' = TRUE
    /\ liveKeys' = nextKeys
    /\ ephemeralKeys' = ephemeralKeys \intersect nextKeys
    /\ readerBundleGen' = nextGen
    /\ readerThemeGen' = nextGen
    /\ UNCHANGED <<lockedIntact, layerPalette>>

RejectBroken ==
    UNCHANGED vars

RefuseLocked ==
    UNCHANGED vars

ApplyValidPalette(pal) ==
    /\ pal \in Palettes
    /\ pal # layerPalette
    /\ LET ng == IF liveGen = 1 THEN 2 ELSE 1 IN
       /\ layerPalette' = pal
       /\ liveGen' = ng
       /\ lastGoodGen' = ng
       /\ readerBundleGen' = ng
       /\ readerThemeGen' = ng
       /\ UNCHANGED <<liveTested, liveKeys, ephemeralKeys, lockedIntact>>

\* Reversed fault witnesses (disabled unless Fault selects them)
FaultPublishUntested(nextGen) ==
    /\ Fault = "UntestedLive"
    /\ nextGen \in Gens
    /\ nextGen # liveGen
    /\ liveGen' = nextGen
    /\ lastGoodGen' = nextGen
    /\ liveTested' = FALSE
    /\ readerBundleGen' = nextGen
    /\ readerThemeGen' = nextGen
    /\ UNCHANGED <<liveKeys, ephemeralKeys, lockedIntact, layerPalette>>

FaultDropLastGood ==
    /\ Fault = "DropLastGood"
    /\ LET ng == IF liveGen = 1 THEN 2 ELSE 1 IN
       /\ liveGen' = ng
       /\ readerBundleGen' = ng
       /\ readerThemeGen' = ng
       /\ UNCHANGED <<lastGoodGen, liveTested, liveKeys, ephemeralKeys, lockedIntact, layerPalette>>

FaultLockedBypass ==
    /\ Fault = "LockedBypass"
    /\ lockedIntact' = FALSE
    /\ UNCHANGED <<liveGen, lastGoodGen, liveTested, liveKeys, ephemeralKeys,
                 layerPalette, readerBundleGen, readerThemeGen>>

FaultTornUiState(nextGen) ==
    /\ Fault = "TornUiState"
    /\ nextGen \in Gens
    /\ nextGen # liveGen
    /\ readerBundleGen' = nextGen
    /\ UNCHANGED <<liveGen, lastGoodGen, liveTested, liveKeys, ephemeralKeys,
                 lockedIntact, layerPalette, readerThemeGen>>

Next ==
    \/ \E k \in liveKeys : AddEphemeral(k)
    \/ \E ng \in Gens, nk \in (SUBSET Keys \ {{}}) : CleanSwap(ng, nk)
    \/ RejectBroken
    \/ RefuseLocked
    \/ \E p \in Palettes : ApplyValidPalette(p)
    \/ \E ng \in Gens : FaultPublishUntested(ng)
    \/ FaultDropLastGood
    \/ FaultLockedBypass
    \/ \E ng \in Gens : FaultTornUiState(ng)

Spec == Init /\ [][Next]_vars

\* Core safety invariants
TestedBeforeLive == liveTested = TRUE
LastGoodPreserved == liveGen = lastGoodGen
LockedSettingsPreserved == lockedIntact = TRUE
AtomicReaderAndCleanEphemeral ==
    /\ readerBundleGen = readerThemeGen
    /\ ephemeralKeys \subseteq liveKeys
=============================================================================
