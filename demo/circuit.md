---
title: Circuit simulation
tags: [demo]
visibility: private
type: note
created: 2025-01-02T09:00:00Z
updated: 2025-02-02T09:00:00Z
---
A `circuit` block runs a circuit in the built-in simulator. This one is an
RC low-pass filter: a 5 V, 50 Hz source, a 1 kΩ resistor and a 10 µF
capacitor. The graph shows the capacitor's voltage and current.

```circuit
<cir f="1" ts="0.000005" ic="10.20027730826997" cb="50" pb="50" vr="5" mts="5e-11">
  <v x="176 288 176 128" f="0" wf="1" fr="50" maxv="5"/>
  <r x="176 128 336 128" f="0" r="1000"/>
  <c x="336 128 336 288" f="0" c="0.00001" iv="0.001" sr="0"/>
  <w x="176 288 336 288" f="0"/>
  <g x="176 288 176 320" f="0"/>
  <o en="2" sp="64" f="x3" p="0">
    <p v="0" sc="2.5"/>
    <p v="3" sc="0.0125"/>
  </o>
</cir>
```

The simulation is view-only. To change it, edit the block.
