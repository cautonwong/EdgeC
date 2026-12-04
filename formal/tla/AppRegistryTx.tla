--------------------------- MODULE AppRegistryTx ---------------------------
(* D-60 safety model of one atomic SQLite transaction spanning app_registry,
   app_point and app_grant, plus the in-memory grant snapshot and generation.

   The database transaction is modelled as staged/committed state:
     Begin*   copies committed -> staged and applies the intended mutation
     Commit   copies staged -> committed, bumps gen, refreshes the cache
     Crash    discards staged; committed stays exactly as before (rollback)
     Restart  reloads the cache from committed (durable source of truth)

   Invariants:
     CommittedConsistent   grants/points only exist for installed apps
     ReadersSeeCommitted   when no tx is open, cache == committed and gen
     StaleHandleDenied     a handle resolved at an older generation whose
                           grant is now absent is denied_revoked
     RevocationBumpsGen    any grant-set change committed comes with +gen
     GenerationMonotonic   gen never decreases across commits
*)
EXTENDS Naturals, FiniteSets

CONSTANTS
    Apps,
    Caps,
    Scopes,
    Points,
    MaxGen

VARIABLES
    committedInstalled,
    committedGrants,
    committedPoints,
    gen,
    stagedInstalled,
    stagedGrants,
    stagedPoints,
    txOpen,
    cacheInstalled,
    cacheGrants,
    cacheGen,
    handles,        \* set of [app |-> a, cap |-> c, scope |-> s, gen |-> g]
    lastGen,        \* generation before the most recent commit
    lastGrants      \* grant set at generation lastGen

vars == << committedInstalled, committedGrants, committedPoints, gen,
           stagedInstalled, stagedGrants, stagedPoints, txOpen,
           cacheInstalled, cacheGrants, cacheGen, handles, lastGen, lastGrants >>

AllGrants == Apps \X Caps \X Scopes
AllPoints == Apps \X Points

Init ==
    /\ committedInstalled = {}
    /\ committedGrants = {}
    /\ committedPoints = {}
    /\ gen = 0
    /\ stagedInstalled = {}
    /\ stagedGrants = {}
    /\ stagedPoints = {}
    /\ txOpen = FALSE
    /\ cacheInstalled = {}
    /\ cacheGrants = {}
    /\ cacheGen = 0
    /\ handles = {}
    /\ lastGen = 0
    /\ lastGrants = {}

\* Begin: copy the committed snapshot into the staging area.
BeginInstall(a) ==
    /\ ~txOpen
    /\ a \in Apps
    /\ a \notin committedInstalled
    /\ stagedInstalled' = committedInstalled \cup {a}
    /\ stagedGrants' = committedGrants
    /\ stagedPoints' = committedPoints
    /\ txOpen' = TRUE
    /\ UNCHANGED << committedInstalled, committedGrants, committedPoints, gen,
                    cacheInstalled, cacheGrants, cacheGen, handles, lastGen, lastGrants >>

BeginUninstall(a) ==
    /\ ~txOpen
    /\ a \in committedInstalled
    /\ stagedInstalled' = committedInstalled \ {a}
    /\ stagedGrants' = { g \in committedGrants : g[1] # a }
    /\ stagedPoints' = { p \in committedPoints : p[1] # a }
    /\ txOpen' = TRUE
    /\ UNCHANGED << committedInstalled, committedGrants, committedPoints, gen,
                    cacheInstalled, cacheGrants, cacheGen, handles, lastGen, lastGrants >>

BeginGrant(a, c, s) ==
    /\ ~txOpen
    /\ a \in committedInstalled
    /\ <<a, c, s>> \in AllGrants
    /\ stagedInstalled' = committedInstalled
    /\ stagedGrants' = committedGrants \cup {<<a, c, s>>}
    /\ stagedPoints' = committedPoints
    /\ txOpen' = TRUE
    /\ UNCHANGED << committedInstalled, committedGrants, committedPoints, gen,
                    cacheInstalled, cacheGrants, cacheGen, handles, lastGen, lastGrants >>

BeginRevoke(a, c, s) ==
    /\ ~txOpen
    /\ <<a, c, s>> \in committedGrants
    /\ stagedInstalled' = committedInstalled
    /\ stagedGrants' = committedGrants \ {<<a, c, s>>}
    /\ stagedPoints' = committedPoints
    /\ txOpen' = TRUE
    /\ UNCHANGED << committedInstalled, committedGrants, committedPoints, gen,
                    cacheInstalled, cacheGrants, cacheGen, handles, lastGen, lastGrants >>

BeginAddPoint(a, p) ==
    /\ ~txOpen
    /\ a \in committedInstalled
    /\ <<a, p>> \in AllPoints
    /\ stagedInstalled' = committedInstalled
    /\ stagedGrants' = committedGrants
    /\ stagedPoints' = committedPoints \cup {<<a, p>>}
    /\ txOpen' = TRUE
    /\ UNCHANGED << committedInstalled, committedGrants, committedPoints, gen,
                    cacheInstalled, cacheGrants, cacheGen, handles, lastGen, lastGrants >>

\* Atomic commit: every staged row becomes visible with one generation bump,
\* and the cache is refreshed from the committed snapshot.
Commit ==
    /\ txOpen
    /\ gen < MaxGen
    /\ committedInstalled' = stagedInstalled
    /\ committedGrants' = stagedGrants
    /\ committedPoints' = stagedPoints
    /\ lastGen' = gen
    /\ lastGrants' = committedGrants
    /\ gen' = gen + 1
    /\ cacheInstalled' = stagedInstalled
    /\ cacheGrants' = stagedGrants
    /\ cacheGen' = gen + 1
    /\ txOpen' = FALSE
    /\ UNCHANGED << handles, stagedInstalled, stagedGrants, stagedPoints >>

\* Crash before COMMIT: SQLite rolls back, staged rows never become visible.
Crash ==
    /\ txOpen
    /\ txOpen' = FALSE
    /\ UNCHANGED << committedInstalled, committedGrants, committedPoints, gen,
                    stagedInstalled, stagedGrants, stagedPoints,
                    cacheInstalled, cacheGrants, cacheGen, handles, lastGen, lastGrants >>

\* Restart reloads readers from the durable committed snapshot.
Restart ==
    /\ ~txOpen
    /\ cacheInstalled' = committedInstalled
    /\ cacheGrants' = committedGrants
    /\ cacheGen' = gen
    /\ UNCHANGED << committedInstalled, committedGrants, committedPoints, gen,
                    stagedInstalled, stagedGrants, stagedPoints, txOpen, handles,
                    lastGen, lastGrants >>

\* Resolve returns a handle tagged with the generation it was resolved at.
Resolve(a, c, s) ==
    /\ <<a, c, s>> \in committedGrants
    /\ handles' = handles \cup {[app |-> a, cap |-> c, scope |-> s, gen |-> gen]}
    /\ UNCHANGED << committedInstalled, committedGrants, committedPoints, gen,
                    stagedInstalled, stagedGrants, stagedPoints, txOpen,
                    cacheInstalled, cacheGrants, cacheGen, lastGen, lastGrants >>

Stutter == UNCHANGED vars

Next ==
    \/ \E a \in Apps : BeginInstall(a) \/ BeginUninstall(a)
    \/ \E a \in Apps, c \in Caps, s \in Scopes : BeginGrant(a, c, s) \/ BeginRevoke(a, c, s)
    \/ \E a \in Apps, p \in Points : BeginAddPoint(a, p)
    \/ Commit \/ Crash \/ Restart
    \/ \E a \in Apps, c \in Caps, s \in Scopes : Resolve(a, c, s)
    \/ Stutter

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ committedInstalled \subseteq Apps
    /\ committedGrants \subseteq AllGrants
    /\ committedPoints \subseteq AllPoints
    /\ stagedInstalled \subseteq Apps
    /\ stagedGrants \subseteq AllGrants
    /\ stagedPoints \subseteq AllPoints
    /\ gen \in 0..MaxGen
    /\ cacheInstalled \subseteq Apps
    /\ cacheGrants \subseteq AllGrants
    /\ cacheGen \in 0..MaxGen
    /\ lastGen \in 0..MaxGen

CommittedConsistent ==
    /\ \A g \in committedGrants : g[1] \in committedInstalled
    /\ \A p \in committedPoints : p[1] \in committedInstalled

ReadersSeeCommitted ==
    ~txOpen =>
        /\ cacheInstalled = committedInstalled
        /\ cacheGrants = committedGrants
        /\ cacheGen = gen

GenerationMonotonic ==
    gen >= lastGen

RevocationBumpsGen ==
    (committedGrants # lastGrants) => gen = lastGen + 1

\* The authorization check every Host call performs against the cache.
CheckGrant(h) ==
    IF <<h.app, h.cap, h.scope>> \in cacheGrants
    THEN "allowed"
    ELSE IF h.gen < cacheGen THEN "denied_revoked"
    ELSE "denied_not_granted"

\* A handle resolved before the revoke must not be usable afterwards; it sees
\* the current cache and therefore the revocation.
StaleHandleDenied ==
    \A h \in handles :
        (<<h.app, h.cap, h.scope>> \notin committedGrants /\ h.gen < gen)
            => CheckGrant(h) = "denied_revoked"

===============================================================================
