# Audio quality and Soul presentation

Audio quality evaluation spans Core audio route-graph composition and pure path analysis
(`core/audio/include/ao/audio/` and `core/audio/src/`), coherent snapshot publication in
application runtime, and shared UIModel presentation (`AudioQualityFormatter` and
`AobusSoulViewModel` under `app/uimodel/include/ao/uimodel/playback/`).

## Route graph ownership and publication

```text
Engine::RouteStatus          BackendProvider flow::Graph
         \                              /
          v                            v
               Player merged graph
                       |
                       v
              analyzeAudioQuality
                       |
                       v
      PlaybackService coherent PlaybackSnapshot
                       |
                       v
   UIModel: AudioQualityFormatter + AobusSoulViewModel
         /          |           |            \
        v           v           v             v
       GTK         TUI        WinUI      AppKit Soul
```

- **`Engine` and `BackendProvider`:** `Engine` supplies Aobus-side route truth
  (`sourceFormat`, lossiness, decoder and `Engine` `PcmFormat`, `ChannelLayoutOrigin`,
  `RouteAnchor`, and playback generation). Concrete `BackendProvider`s publish observed
  system `flow::Graph` snapshots (`Stream`, `Intermediary`, `Sink`, external inputs, volume
  provenance, mute, format, and `ChannelDeliveryEvidence`) without fabricating unverified
  endpoints.
- **`Player` composition:** `Player` is the sole join point. Foreign provider callbacks hop
  through `Player`'s callback gate onto the runtime callback executor, validate route and
  playback generations, replace provider evidence on the Aobus graph prefix (`ao-source` →
  decoder → `Engine`), run `analyzeAudioQuality`, and update `Player::Status`. During
  teardown, `PlaybackBootstrap` closes transport publication before `Player` releases graph
  subscriptions and `Engine` activity.
- **Runtime and UIModel boundaries:** On `Player` quality callbacks, `PlaybackTransport`
  refreshes `PlaybackState` and `PlaybackService` rereads live state rather than publishing
  the private event payload (so a gain change can carry a newer `elapsed` sample without
  advancing either clock revision), emitting a coherent `PlaybackSnapshot`
  (`transport.quality` and `transport.ready`) only when semantic content changes. UIModel
  formats headlines, node/finding labels, categories, channel notes, and Soul state from
  `QualityResult` without traversing `flow::Graph` or calling `Player`/`Engine`; frontends
  render ordered `assessments` and UIModel categories without owning separate severity
  tables.

## Path selection, axes, and confidence

`analyzeAudioQuality(flow::Graph const&)` is a pure function of one immutable graph
snapshot:

1. Traversal starts at `ao-source`. An empty graph or missing `ao-source` yields no path:
   ratings remain `Unknown`, `assessments` is empty, and `fullyVerified` retains its default
   `true`.
2. Active outgoing connections are searched depth-first in stored connection order, visiting
   each node at most once. Any branch reaching a `Sink` takes precedence over branches from
   which no `Sink` is reachable; the first Sink-reaching chain wins.
3. When no `Sink` is reachable, traversal follows the first active outgoing connection at
   each node until exhaustion or the first repeated node, producing an analyzed path with
   `fullyVerified = false`.

Every node on the selected path emits one `NodeQualityAssessment` (receiving a single
`BitPerfect` finding when no local or incoming finding applies). `QualityResult` separates
four orthogonal dimensions:

- **`sourceQuality`:** Starts `BitwisePerfect` when `ao-source` reports a format; a
  lossy-source property sets `LossySource` on this axis alone.
- **`pipelineQuality`:** Starts `BitwisePerfect` and accumulates every non-source finding
  via `worseQuality`. `overall` records `worseQuality(sourceQuality, pipelineQuality)` for
  sorting and single-value consumers.
- **`fullyVerified`:** For a nonempty path, `true` only when the path reaches a `Sink` and
  every node reports `optFormat` with known precision. Precision is unknown when
  `SignalFormat::precisionBits` is zero or `PcmFormat::encoding` is `SampleEncoding::Unknown`.
- **`channelConfidence`:** Grades software-path speaker identity and mapping independently
  of numerical fidelity (`Unknown`: incomplete source interpretation or no Sink-reaching
  path; `Unverified`: missing complete identity or `isMapped` at a required boundary;
  `Inferred`: retains `Inferred` source origin; `Verified`: complete identity and native
  mapping throughout the software path). `Verified` can coexist with `ChannelMapping`
  findings and never asserts physical speaker wiring.

## Severity ranks, findings, and round-trip proof

`worseQuality` orders `Quality` by rank (`Unknown` means unrated rather than worst
degradation):

| Rank | `Quality`            | Semantic meaning                                   | Default `AudioQualityCategory` |
| ---: | -------------------- | -------------------------------------------------- | ------------------------------ |
|    0 | `Unknown`            | No usable rating                                   | `Unknown`                      |
|    1 | `BitwisePerfect`     | No digital-path modification                       | `Medal`                        |
|    2 | `LosslessPadded`     | Bit-transparent integer widening                   | `Positive`                     |
|    3 | `LosslessFloat`      | Bit-transparent float mapping or proven round trip | `Positive`                     |
|    4 | `LinearIntervention` | Conversion, software/unknown gain, mute, or mixing | `Diagnostic`                   |
|    5 | `LossySource`        | Encoded source is lossy                            | `Informational`                |
|    6 | `Clipped`            | Reserved measured sample-level clipping            | `Clipped`                      |

### Node-property findings

- **`LossySource`** (`LossySource`): attached to `ao-source` when the encoded stream is
  lossy.
- **`SoftwareVolumeModification`** (`LinearIntervention`): non-unity software attenuation,
  carrying positive minimum reported gain (or maximum gain when minimum is absent).
- **`SoftwareAmplification`** (`LinearIntervention`, UIModel category overridden to
  `Warning`): maximum software gain `> 1.0F + 1e-4F`, representing clipping risk rather than
  measured sample clipping.
- **`HardwareVolumeModification`** (`BitwisePerfect`): non-unity hardware volume; neutral to
  digital-path quality.
- **`UnclassifiedVolumeModification`** (`LinearIntervention`): non-unity gain of unknown
  hardware/software provenance.
- **`Muted`** (`LinearIntervention`): application software mute or observed hardware switch
  mute in graph evidence.
- **`MixedSources`** (`LinearIntervention`): active external inputs into a path node,
  carrying sorted unique application names (empty when unnamed).

ALSA publishes volume, effective mute (combining application mute with read-only hardware
switches for graph evidence only), and hardware/software provenance from one
mutex-consistent mixer snapshot
([audio execution](audio-execution.md#alsa-mixer-and-software-volume-fallback)); Core Audio
separates client PCM stream format from downstream AUHAL signal numerics and reports
per-instance AUHAL gain as software volume.

### Format transitions and integer round-trip proof

For each adjacent node pair with reported formats, destination-attached findings evaluate
rate, channels, and representation independently ([decoding and PCM](decoding-and-pcm.md)):

- **Sample rate:** Any rate change emits `Resampling` (`LinearIntervention`).
- **Channels and roles:** `ChannelMapping` (`LinearIntervention`) is emitted at the
  receiving node when channel counts differ, known WAVE roles conflict (across adjacent
  nodes or between a node's format mask and its own `nativeSpeakerMask`), or native
  `hasSharedConversion` is set on that receiving boundary. A complete assigned-WAVE
  `nativeSpeakerMask` establishes a per-continuation role anchor so downstream nodes
  repeating that output do not duplicate the finding; missing or compatible partial roles
  remain confidence uncertainty (`channelConfidence`) without emitting `ChannelMapping` or
  invalidating numerical round-trip proof.
- **Representation and round-trip proof:** The analyzer evaluates representation changes
  only when both adjacent nodes have known precision. Unknown precision suppresses lossless,
  round-trip, and truncation findings for that pair without affecting sample rate, channel,
  or gain analysis. Integer round-trip proof starts only at an integer `ao-source` with
  known precision.
  - Integer-to-integer widening (`destination nominal bits >= previous`) emits
    `LosslessPadding` (`LosslessPadded`).
  - Float-to-float widening emits `LosslessFloat`; float narrowing emits `Truncation`
    (`LinearIntervention`).
  - An observed conversion from signed integer to 32-bit float (`Float32Le` or a 32-bit
    floating-point `SignalFormat`) emits `LosslessFloat` if either the incoming integer
    precision or the proven source precision is at most 25 bits including the sign bit;
    otherwise it emits `Truncation`. With 24 bits of significand precision, binary32
    represents every integer in `[-2^24, 2^24 - 1]` exactly, but not every 26-bit integer.
  - Integer narrowing or `Float32Le`-to-integer conversion emits `LosslessRoundTrip`
    (`LosslessPadded` or `LosslessFloat`) **only** when round-trip proof remains valid and
    the destination encoding's nominal bits `>=` proven source `precisionBits` (for example,
    `24`-bit source → `Signed32Le` → `24`-bit hardware endpoint); otherwise it emits
    `Truncation`.
  - Round-trip proof survives `LosslessPadding` and `LosslessFloat` and is invalidated by
    any missing node format, unknown precision, software or unclassified volume modification,
    amplification, mute, `Resampling`, `ChannelMapping`, `Truncation`, or `MixedSources`.

## UIModel formatting, headline precedence, and channel notes

`AudioQualityFormatter` selects localized messages from the catalog
([text catalog](../presentation/text-catalog.md#mapping-and-fallback-contracts)):

- `Unknown` raw conclusions and `Unknown` / `BitPerfect` finding labels format as empty
  strings; `HardwareVolumeModification` formats a node detail label while remaining excluded
  from visible headline findings.
- Positive finite gain formats as signed dB with one fractional digit. `formatLabel` renders
  sample rate (`kHz` with one decimal), bit count (`SignalFormat` shows logical
  `precisionBits` with `b`/`f`; `PcmFormat` shows concrete container bits), and localized
  channel text.
- Unlike count-only library track fields, runtime quality labels use localized Mono and
  Stereo strictly for effective masks `0x4` (1 ch) and `0x3` (2 ch). Zero masks render
  generic channel counts (`2 ch`), other valid assigned WAVE masks list standard role tokens
  in ascending bit order, and any unknown or reserved bit falls back to the full raw
  hexadecimal mask. `Resampling` and `ChannelMapping` show endpoints when distinct (using
  `optFromSpeakerMask` / `optToSpeakerMask` constraints when present, or the generic label
  when counts and effective masks match).

`AudioQualityFormatter::presentation` evaluates the first matching headline rule:

| Priority | Condition                                                                                                                                    | Headline meaning                                  | `AudioQualityCategory` | GTK CSS class              |
| -------: | -------------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------- | ---------------------- | -------------------------- |
|        1 | `overall == Unknown`                                                                                                                         | No usable pipeline rating                         | `Unknown`              | none                       |
|        2 | Any `SoftwareAmplification` finding                                                                                                          | Clipping risk                                     | `Warning`              | `ao-quality-warning`       |
|        3 | Any `Muted`, `Truncation`, `Resampling`, `SoftwareVolumeModification`, `UnclassifiedVolumeModification`, `MixedSources`, or `ChannelMapping` | Pipeline intervention                             | `Diagnostic`           | `ao-quality-diagnostic`    |
|        4 | `!fullyVerified`                                                                                                                             | Incomplete format or path evidence                | `Informational`        | `ao-quality-informational` |
|        5 | Any `LosslessPadding`, `LosslessRoundTrip`, or `LosslessFloat`                                                                               | Signal preserved                                  | `Positive`             | `ao-quality-positive`      |
|        6 | `sourceQuality == LossySource`                                                                                                               | Clean delivery of lossy source                    | `Informational`        | `ao-quality-informational` |
|        7 | No visible findings and `sourceQuality == BitwisePerfect`                                                                                    | Bit-perfect PCM at the observed software boundary | `Medal`                | `ao-quality-medal`         |
|        8 | Otherwise                                                                                                                                    | Clean delivery                                    | `Positive`             | `ao-quality-positive`      |

Raw `Quality::Clipped` maps to `AudioQualityCategory::Clipped` (`ao-quality-clipped`);
shared palette tokens live in
[`asset/brand/Soul.md`](../../../asset/brand/Soul.md#color-tokens).

`AudioQualityPresentation::channelNote` reports layout uncertainty independently and never
downgrades numerical headlines:

| `assessments` state | `channelConfidence` | `channelNote` meaning          |
| ------------------- | ------------------- | ------------------------------ |
| Empty               | Any                 | Empty (no observed pipeline)   |
| Nonempty            | `Unknown`           | Channel layout not identified  |
| Nonempty            | `Unverified`        | Channel delivery not proved    |
| Nonempty            | `Inferred`          | Source channel layout inferred |
| Nonempty            | `Verified`          | Empty (no warning)             |

GTK and TUI quality panels render `channelNote` as a secondary row; the shared Now Playing
plain-text fallback places it on a separate line for WinUI tooltips and AppKit fallback
tooltips (AppKit restores its localized Output Device tooltip when the shared fallback is
empty).

## Soul aura and motion

`AobusSoulViewModel` and `AobusSoulAnimationState` own toolkit-neutral motion and aura
state:

- **Motion modes and transitions:** `Playing` selects `Animating` (advancing active elapsed
  time and easing speed from rest to full over `1/φ` ≈ `0.618 s` on resume). `Paused`
  selects `Frozen` (easing speed back to zero over `1/φ` and holding breath, rotation,
  luminance, and hue phase so resume continues from the retained phase). `Idle`, `Opening`,
  `Buffering`, `Seeking`, `Stopping`, and `Error` select `Dormant` and immediately reset
  elapsed time and motion samples. The first aura adopts immediately; later aura changes
  cross-fade in OKLab over `1/φ` without moving frozen motion phase.
- **Aura priority (`Playing` and `Paused` only; all other transport states select
  `Dormant`):**
  1. `!ready` → `Veiled`
  2. `overall == Clipped` or `pipelineQuality == Clipped` → `Burning`
  3. `pipelineQuality == LinearIntervention` → `Turbulent`
  4. `!fullyVerified`, or `sourceQuality` is `LossySource` or `Unknown` → `Veiled`
  5. `pipelineQuality == BitwisePerfect` → `Radiant`
  6. `pipelineQuality` is `LosslessPadded` or `LosslessFloat` → `Flowing`
  7. `pipelineQuality` is `LossySource` or `Unknown` → `Veiled`

  `channelConfidence` never selects an aura.

- **Frontend clock contract:** Adapters drive frame clocks while `needsFrames()` is `true`
  and call `settle()` when halting updates early (reduced motion, hidden/unmapped widgets,
  or playback-coupled frame sources) so wall time elapsed while settled never advances
  motion phase.

## Related documents

- [Playback](README.md)
- [Audio execution](audio-execution.md)
- [Decoding and PCM](decoding-and-pcm.md)
- [Presentation](../presentation/README.md)
- [Text catalog](../presentation/text-catalog.md)
