------------------------------ MODULE SboControl ------------------------------
\* Select-Before-Operate control plane for components/control/edge_sbo.c.
\* Bounded model: Tokens are the select tokens, TTL the select window, MaxTime
\* the tick horizon. Enforce=FALSE (negative cfg) permits an operate without a
\* live matching select, which must violate NoIllegalOperate.
EXTENDS Naturals

CONSTANTS MaxTime, TTL, Tokens, Enforce

VARIABLES now, live, token, expires, bad

vars == <<now, live, token, expires, bad>>

Live == live /\ now <= expires

Init == now = 0 /\ live = FALSE /\ token = 0 /\ expires = 0 /\ bad = 0

Select(t) ==
    /\ t \in Tokens
    /\ ~Live
    /\ live' = TRUE
    /\ token' = t
    /\ expires' = now + TTL
    /\ now' = now
    /\ bad' = bad

Cancel(t) ==
    /\ Live
    /\ t = token
    /\ live' = FALSE
    /\ token' = token
    /\ expires' = expires
    /\ now' = now
    /\ bad' = bad

Operate(t) ==
    \/ \* Legal path: a live select for this token exists.
       /\ Live
       /\ t = token
       /\ live' = FALSE
       /\ token' = token
       /\ expires' = expires
       /\ now' = now
       /\ bad' = bad
    \/ \* Negative-only path: enforcement off admits an illegal operate.
       /\ Enforce = FALSE
       /\ (~Live \/ t /= token)
       /\ live' = FALSE
       /\ token' = token
       /\ expires' = expires
       /\ now' = now
       /\ bad' = bad + 1

Tick ==
    /\ now < MaxTime
    /\ now' = now + 1
    /\ UNCHANGED <<live, token, expires, bad>>

Next ==
    \/ Select(1) \/ Select(2)
    \/ Cancel(1) \/ Cancel(2)
    \/ Operate(1) \/ Operate(2)
    \/ Tick

Spec == Init /\ [][Next]_vars

\* An operate never succeeds without a live select for the presented token.
NoIllegalOperate == bad = 0

\* A live select always carries a bounded expiry in the tick horizon.
ExpiryBounded == live => expires <= MaxTime + TTL

=============================================================================
