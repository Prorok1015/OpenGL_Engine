Made for the tests with libvorbis (`vorbis_encode_init_vbr`, quality 0.3); no third-party sound. The tones
have a new page after every six packets of sound.

- `tone_mono.ogg`: 440 Hz, level 0.5, 48000 Hz, 24000 frames.
- `tone_stereo.ogg`: the same tone at 44100 Hz, 22050 frames; the right channel at level 0.25.
- `huge_codebook.ogg`: a valid tone of 4800 frames whose setup header has one more codebook, unused, of 2^22 entries, which takes
  a few bytes. libvorbis 1.3.7 puts 48 MB on the stack for it and crashes (#1971, #1981).
