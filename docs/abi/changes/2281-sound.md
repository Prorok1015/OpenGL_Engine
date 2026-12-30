#2281 (sound in a browser): aud::queued_output and aud::sound_queue are exports in a base-only header (include_base/), which a game
module does not see. No type changes: the layout key stays.
