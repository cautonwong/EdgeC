------------------------------ MODULE CalibrationHysteresis ------------------------------
\* Abstract discrete alarm state machine for components/calibration's push().
\* The continuous measurement range is abstracted to five zones relative to the
\* low/low+hysteresis/high-hysteresis/high thresholds. Debounce is modelled with
\* a pending target plus pending_since/now counters; EnforceHysteresis=FALSE
\* (negative cfg) lets high_band clear HIGH (and low_band clear LOW), which must
\* violate HysteresisRespected.
\*
\* Band == 0 semantics (matching edge_calibration.c next_alarm):
\* y == high belongs to above_high (alarm stays latched), y == low belongs to
\* below_low (alarm stays latched). Clearing requires strictly crossing the
\* threshold: y < high to clear HIGH, y > low to clear LOW, mirroring the
\* implementation guards `y <= high - band && y < high` (HIGH clear) and
\* `y >= low + band && y > low` (LOW clear). For band > 0 the high_band and
\* low_band zone definitions are unchanged (Release bands: HIGH clears at
\* y <= high - hysteresis, LOW at y >= low + hysteresis).
EXTENDS Naturals

CONSTANTS Debounce, MaxTime, EnforceHysteresis

VARIABLES now, alarm, pending, pending_since, bad, high_ok

vars == <<now, alarm, pending, pending_since, bad, high_ok>>

Zones == {"below_low", "low_band", "mid", "high_band", "above_high"}

\* Release bands: HIGH clears at y <= high - hysteresis (<= high-hyst), LOW at
\* y >= low + hysteresis (>= low+hyst).
ClearHighZone(z) == z \in {"below_low", "low_band", "mid"}
ClearLowZone(z) == z \in {"mid", "high_band", "above_high"}

\* Alarm target for the current state and sampled zone. Direct jumps between
\* opposite alarm regions take precedence over hysteresis release.
NextAlarm(a, z) ==
    IF a = "none" THEN
        IF z = "above_high" THEN "high"
        ELSE IF z = "below_low" THEN "low"
        ELSE "none"
    ELSE IF a = "high" THEN
        IF z = "below_low" THEN "low"
        ELSE IF z \in {"low_band", "mid"} THEN "none"
        ELSE IF z = "high_band" THEN (IF EnforceHysteresis THEN "high" ELSE "none")
        ELSE "high"
    ELSE IF a = "low" THEN
        IF z = "above_high" THEN "high"
        ELSE IF z \in {"mid", "high_band"} THEN "none"
        ELSE IF z = "low_band" THEN (IF EnforceHysteresis THEN "low" ELSE "none")
        ELSE "low"
    ELSE a

Init ==
    /\ now = 0
    /\ alarm = "none"
    /\ pending = "idle"
    /\ pending_since = 0
    /\ bad = 0
    /\ high_ok = TRUE

Sample(z) ==
    /\ z \in Zones
    /\ now < MaxTime
    /\ LET target == NextAlarm(alarm, z)
           newer == target /= alarm
           elapsed == now - pending_since
           immediate == Debounce = 0
           due == (pending = target) /\ (elapsed >= Debounce)
           firing == newer /\ (immediate \/ due)
           starting == newer /\ ~firing
           new_alarm == IF firing THEN target ELSE alarm
       IN
       /\ alarm' = new_alarm
       /\ pending' = (IF firing \/ ~newer THEN "idle" ELSE target)
       /\ pending_since' =
            IF firing THEN now
            ELSE IF starting /\ (pending /= target) THEN now
            ELSE pending_since
       /\ high_ok' =
            IF new_alarm = "high"
            THEN (IF firing /\ target = "high" THEN TRUE ELSE high_ok)
            ELSE FALSE
       /\ bad' =
            bad + (IF firing /\ target = "none" /\ alarm = "high" /\ ~ClearHighZone(z)
                   THEN 1
                   ELSE IF firing /\ target = "none" /\ alarm = "low" /\ ~ClearLowZone(z)
                   THEN 1
                   ELSE 0)
       /\ now' = now + 1

\* Terminal stutter: once now reaches MaxTime no sample can fire, so the
\* model idles without changing state instead of deadlocking.
Done ==
    /\ now = MaxTime
    /\ UNCHANGED vars

Next ==
    \/ Sample("below_low")
    \/ Sample("low_band")
    \/ Sample("mid")
    \/ Sample("high_band")
    \/ Sample("above_high")
    \/ Done

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ now \in 0..MaxTime
    /\ alarm \in {"none", "high", "low"}
    /\ pending \in {"idle", "none", "high", "low"}
    /\ pending_since \in 0..MaxTime
    /\ bad \in Nat
    /\ high_ok \in BOOLEAN

\* (1) HIGH is only entered after Debounce consecutive supporting samples;
\* high_ok is latched only by a debounced firing to "high".
HighRaisedAfterDebounce == (alarm = "high") => high_ok

\* (2) A HIGH/LOW clear only happens in a zone outside the hysteresis band.
\* With EnforceHysteresis=FALSE, clearing from high_band/low_band increments bad.
HysteresisRespected == bad = 0

=============================================================================
