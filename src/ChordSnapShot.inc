    // --chordsnapshot <prefix> (calvinw fork): Snap to chords through the real Piano roll, offscreen: notes drawn, painted,
    // dragged and nudged with the mouse and the keys land on the Chord lane's chords; pictures of the chord map.
    // Run it with LYNX_PROFILE_DIR set to an empty folder. prefix-checks.txt lists what was checked. Included in the app class of Main.cpp.
    bool runChordSnapShot (const juce::String& prefix)
    {
        using namespace lynx;
        juce::LookAndFeel::setDefaultLookAndFeel (&lookAndFeel);
        juce::StringArray report;
        bool allOk = true;
        const auto check = [&report, &allOk] (const char* name, bool ok, const juce::String& detail = {}) {
            report.add (juce::String (name) + "=" + (ok ? "OK" : "FAIL") + (detail.isEmpty() ? juce::String() : " " + detail));
            allOk = allOk && ok;
        };
        const auto out = [&prefix] (const char* name) { return prefix + "-" + name + ".png"; };
        ui::motion::enabled() = false;
        layoutstyle::setCurrent (layoutstyle::Style::pattern);
        const auto bar = (std::int64_t) 4 * ppq, beat = (std::int64_t) ppq;

        AudioEngine engine (false);
        {
            auto song = Song::makeDefault();
            song.playlist.clear();
            song.patterns.resize (1);
            song.patterns[0].notes.clear();
            song.patterns[0].lengthTicks = 4 * bar;
            const int roots[] = { 9, 5, 0, 7 }, qualities[] = { 1, 0, 0, 0 }; // Am F C G
            for (int i = 0; i < 4; ++i)
            {
                SongChord c;
                c.start = i * bar;
                c.length = bar;
                c.root = roots[i];
                c.quality = qualities[i];
                song.chords().push_back (c);
            }
            engine.setSong (std::move (song));
        }
        engine.dispatchPendingMessages();
        PianoRollComponent roll (engine);
        roll.setBounds (0, 0, 1200, 640);
        roll.setVisible (true);
        engine.sendChangeMessage();
        engine.dispatchPendingMessages();

        // one note per beat to look at while finding where a key and a time are on screen
        const auto at = [&] (int key, std::int64_t tick) {
            Note n;
            n.key = key;
            n.start = tick;
            n.length = beat;
            const auto r = roll.noteRectForTests (n);
            return juce::Point<int> ((int) (r.getX() + r.getWidth() * 0.05f), (int) r.getCentreY());
        };
        const auto clear = [&] {
            engine.editSong ([] (Song& s) { s.patterns[0].notes.clear(); });
            engine.dispatchPendingMessages();
        };
        const auto notes = [&] {
            auto list = engine.getSong().patterns[0].notes;
            std::sort (list.begin(), list.end(), [] (const Note& a, const Note& b) { return std::tie (a.start, a.key) < std::tie (b.start, b.key); });
            juce::StringArray s;
            for (const auto& n : list)
                s.add (juce::String (n.key) + "@" + juce::String ((double) n.start / (double) ppq, 2).trimCharactersAtEnd ("0").trimCharactersAtEnd ("."));
            return s.joinIntoString (" ");
        };
        // the view on C4..C6, four bars wide, from two notes there
        const auto resetView = [&] {
        clear();
        engine.editSong ([&] (Song& s) {
            for (const auto k : { 60, 84 })
            {
                Note n;
                n.key = k;
                n.length = beat;
                n.channel = engine.getSelectedChannel();
                s.patterns[0].notes.push_back (n);
            }
        });
        engine.dispatchPendingMessages();
        roll.setPixelsPerTickForTests ((double) (roll.gridAreaForSnapshot().getWidth() - 40) / (double) (4 * bar));
        roll.scrollToNotes (true);
        clear();
        };
        resetView();
        const auto grid = roll.gridAreaForSnapshot();
        const auto visible = [&] (int key) { return grid.contains (at (key, 0)); };
        check ("view_shows_the_keys", visible (64) && visible (80), at (64, 0).toString() + " / " + at (80, 0).toString() + " in " + grid.toString());
        clear();
        roll.setToolForSnapshot (EditTool::pencil);

        const auto draw = [&] (int key, std::int64_t tick) {
            roll.pressForSnapshot (at (key, tick));
            roll.releaseForSnapshot (at (key, tick));
            engine.dispatchPendingMessages();
        };
        const auto melody = [&] (int b) {
            draw (72, b * bar);
            draw (76, b * bar + beat);
            draw (74, b * bar + 2 * beat);
            draw (67, b * bar + 3 * beat);
        };

        // off: the notes stay where they are drawn
        melody (0);
        check ("off_draws_freely", notes() == "72@0 76@1 74@2 67@3", notes());
        savePng (shot::snapshot (roll), out ("off"));
        clear();

        // on: the same C E D G under each chord
        roll.setChordSnap (true);
        check ("switch_on", roll.isChordSnapOn());
        for (int b = 0; b < 4; ++b)
            melody (b);
        check ("drawn_on_the_chords", notes() == "72@0 76@1 72@2 69@3 72@4 77@5 72@6 65@7 72@8 76@9 72@10 67@11 71@12 74@13 74@14 67@15", notes());
        savePng (shot::snapshot (roll), out ("on"));
        savePng (roll.createComponentSnapshot (roll.getLocalBounds(), true, 1.5f), out ("on@150"));
        clear();

        // a drag across a chord change: from A over Am into the F bar, then up a little, then back
        draw (69, 0);
        const auto mods = juce::ModifierKeys (juce::ModifierKeys::leftButtonModifier);
        roll.pressForSnapshot (at (69, 0));
        roll.dragForSnapshot (at (74, 12 * beat), mods);
        engine.dispatchPendingMessages();
        check ("drag_lands_on_the_chord_there", notes() == "74@12", notes());
        roll.dragForSnapshot (at (76, 12 * beat), mods);
        check ("drag_follows_the_mouse", notes() == "74@12", notes()); // E over G: D and G are 2 and 3 away
        roll.dragForSnapshot (at (76, 8 * beat), mods);
        check ("drag_back_over_another_chord", notes() == "76@8", notes());
        roll.dragForSnapshot (at (69, 8 * beat), mods);
        check ("drag_in_time_only_lands_too", notes() == "67@8", notes()); // A over C goes down to G
        roll.dragForSnapshot (at (69, 0), mods);
        check ("drag_back_restores_the_note", notes() == "69@0", notes());
        roll.dragForSnapshot (at (74, 12 * beat), mods);
        roll.releaseForSnapshot (at (74, 12 * beat));
        engine.dispatchPendingMessages();
        check ("released", notes() == "74@12", notes());
        engine.undo();
        engine.dispatchPendingMessages();
        check ("one_undo_step", notes() == "69@0", notes());
        clear();

        // an old off-chord note is left alone by a click
        engine.editSong ([&] (Song& s) {
            Note n;
            n.key = 74;
            n.length = beat;
            n.channel = engine.getSelectedChannel();
            s.patterns[0].notes.push_back (n);
        });
        engine.dispatchPendingMessages();
        draw (74, 0);
        check ("a_click_leaves_an_old_note", notes() == "74@0", notes());
        // the arrow keys: up to the next chord note, right into the next bar
        roll.setSelectionForSnapshot ({ 0 });
        roll.keyForTests (juce::KeyPress (juce::KeyPress::upKey, juce::ModifierKeys::shiftModifier, 0));
        engine.dispatchPendingMessages();
        check ("arrow_up_to_the_next_chord_note", notes() == "76@0", notes());
        clear();

        // the brush: one stroke over all four bars at one height
        roll.setToolForSnapshot (EditTool::brush);
        roll.pressForSnapshot (at (74, 0));
        roll.dragForSnapshot (at (74, 4 * bar - beat), mods);
        roll.releaseForSnapshot (at (74, 4 * bar - beat));
        engine.dispatchPendingMessages();
        {
            const auto list = engine.getSong().patterns[0].notes;
            const auto map = chordsnap::Map { &engine.getSong().chords(), 0, true };
            check ("brush_on_the_chords", list.size() >= 4 && std::all_of (list.begin(), list.end(), [&] (const Note& n) {
                       const auto* c = chordsnap::chordAt (map, n.start);
                       return c != nullptr && chordsnap::inChord (*c, n.key) && std::abs (n.key - 74) <= 2;
                   }), notes());
        }
        savePng (shot::snapshot (roll), out ("brush"));
        clear();
        roll.setToolForSnapshot (EditTool::pencil);

        const auto offChord = [&] {
            const auto map = chordsnap::Map { &engine.getSong().chords(), 0, true };
            juce::StringArray s;
            for (const auto& n : engine.getSong().patterns[0].notes)
                if (const auto* c = chordsnap::chordAt (map, n.start); c != nullptr && ! chordsnap::inChord (*c, n.key))
                    s.add (juce::String (n.key) + "@" + juce::String ((double) n.start / (double) ppq, 2));
            return s.joinIntoString (" ");
        };
        // copies: the bar duplicated under the next chord, a copy pasted, a note held still until it is cloned
        melody (0);
        roll.setSelectionForSnapshot ({ 0, 1, 2, 3 });
        roll.keyForTests (juce::KeyPress ('b', juce::ModifierKeys::commandModifier, 0));
        engine.dispatchPendingMessages();
        check ("duplicate_lands_on_the_next_chord", notes() == "72@0 76@1 72@2 69@3 72@4 77@5 72@6 69@7", notes());
        clear();
        draw (76, 3 * beat);
        roll.setSelectionForSnapshot ({ 0 });
        roll.keyForTests (juce::KeyPress ('c', juce::ModifierKeys::commandModifier, 0));
        roll.keyForTests (juce::KeyPress ('v', juce::ModifierKeys::commandModifier, 0));
        engine.dispatchPendingMessages();
        check ("paste_lands_on_the_chords", engine.getSong().patterns[0].notes.size() == 2 && offChord().isEmpty(), notes());
        clear();
        const auto holdWas = flsettings::options().clickHold.exchange (true);
        draw (76, 4 * beat - roll.gridTicksForSnapshot());
        roll.pressForSnapshot (at (76, 4 * beat - roll.gridTicksForSnapshot()));
        roll.fireHoldForSnapshot();
        roll.releaseForSnapshot (at (76, 4 * beat - roll.gridTicksForSnapshot()));
        engine.dispatchPendingMessages();
        check ("hold_clone_lands_on_the_next_chord", engine.getSong().patterns[0].notes.size() == 2 && offChord().isEmpty(), notes());
        flsettings::options().clickHold.store (holdWas);
        clear();
        // hundreds of random gestures: whatever is drawn, painted, dragged or cloned, every note stays on its chord
        {
            juce::Random random (190);
            juce::StringArray bad;
            int changes = 0;
            auto before = notes();
            const juce::ModifierKeys left (juce::ModifierKeys::leftButtonModifier);
            const juce::ModifierKeys shift (juce::ModifierKeys::leftButtonModifier | juce::ModifierKeys::shiftModifier);
            for (int i = 0; i < 600 && bad.size() < 6; ++i)
            {
                if (i % 20 == 0)
                    resetView();
                const auto brush = random.nextInt (4) == 0;
                roll.setToolForSnapshot (brush ? EditTool::brush : EditTool::pencil);
                const auto& list = engine.getSong().patterns[0].notes;
                auto key = 62 + random.nextInt (20);
                auto tick = (std::int64_t) random.nextInt (62) * (beat / 4);
                if (! brush && ! list.empty() && random.nextBool()) // press on a note that is there
                {
                    const auto& n = list[(std::size_t) random.nextInt ((int) list.size())];
                    key = n.key;
                    tick = n.start;
                }
                if (! roll.gridAreaForSnapshot().reduced (2).contains (at (key, tick)))
                    continue; // (scrolled away: a press there would take the velocity lane's divider)
                const auto m = random.nextInt (5) == 0 ? shift : left;
                juce::String said = juce::String (brush ? "brush " : "pencil ") + (m.isShiftDown() ? "shift " : "") + juce::String (key) + "@" + juce::String ((double) tick / (double) ppq, 2);
                roll.pressForSnapshot (at (key, tick), m);
                for (int d = random.nextInt (4); d > 0; --d)
                {
                    key = juce::jlimit (62, 82, key + random.nextInt (9) - 4);
                    tick = juce::jlimit<std::int64_t> (0, 4 * bar - beat, tick + (random.nextInt (17) - 8) * (beat / 4));
                    roll.dragForSnapshot (at (key, tick).withY (juce::jlimit (roll.gridAreaForSnapshot().getY() + 2, roll.gridAreaForSnapshot().getBottom() - 2, at (key, tick).y)), m);
                    said += " > " + juce::String (key) + "@" + juce::String ((double) tick / (double) ppq, 2);
                }
                if (random.nextInt (6) == 0)
                {
                    roll.fireHoldForSnapshot(); // (a note held still: cloned, or its slide / porta step)
                    said += " hold";
                }
                roll.releaseForSnapshot (at (key, tick));
                engine.dispatchPendingMessages();
                if (const auto now = notes(); now != before)
                {
                    ++changes;
                    before = now;
                }
                if (const auto off = offChord(); off.isNotEmpty())
                {
                    bad.add ("[" + said + ": " + off + "]");
                    clear();
                }
            }
            check ("random_gestures_stay_on_the_chords", bad.isEmpty() && changes > 300, juce::String (changes) + " of 600 changed the notes " + bad.joinIntoString (" "));
        }
        resetView();
        roll.setToolForSnapshot (EditTool::pencil);

        // placed at bar 3, the pattern's first bar is over C
        engine.editSong ([bar] (Song& s) {
            Clip c;
            c.kind = ClipKind::pattern;
            c.pattern = 0;
            c.start = 2 * bar;
            c.length = 2 * bar;
            s.playlist.push_back (c);
        });
        engine.dispatchPendingMessages();
        draw (69, 0);
        draw (72, bar);
        draw (74, 2 * bar);
        check ("placed_at_bar_3", notes() == "67@0 71@4 74@8", notes());
        savePng (shot::snapshot (roll), out ("bar3"));

        roll.setChordSnap (false);
        clear();
        draw (69, 0);
        check ("off_again", notes() == "69@0", notes());

        juce::File (prefix + "-checks.txt").replaceWithText (report.joinIntoString ("\n") + "\n");
        return allOk;
    }
