# Masks what depends on the engine's size and clock, not on the semantics: the placement of
# instances on cores, the core count and clock, cycle counts and times. Checksums, failures,
# certificates, values and every other line are compared as they are.
s/placed on [0-9]+ cores? in N us: .*/placed on the engine (placement masked)/
s/^(engine: interface [0-9.]+), [0-9]+ cores? at [0-9]+ MHz/\1, (size and clock masked)/
s/  cores=[0-9]+  (reductions=[0-9]+)  cycles=[0-9]+/  \1/
/^  [0-9.]+ ms at [0-9]+ MHz: [0-9]+ ticks\/s$/d
s/^([0-9]+ ticks) in [0-9]+ cycles \([0-9.]+ ms\)/\1 (time masked)/
s/(evaluated on the engine) in [0-9.]+ ms$/\1 (time masked)/
s/, built in [0-9]+ us$/, built (time masked)/
s/^(  process .*) on core [0-9]+, /\1 on a core, /
