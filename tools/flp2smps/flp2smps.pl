#!/usr/bin/perl
# flp2smps.pl: converts an FL Studio project (.flp) into a ParadoxEngine SMPS song (.jsonc, the schema of res/SMPS/converted/music).
#
#   flp2smps.pl [options] SONG.flp OUT.jsonc
#     --label NAME       the song's label prefix (default: the .flp's file name)
#     --dac-key K=NAME   a drum key's DAC note, over what the plugin says (repeatable; NAME is a compiler DAC name: Kick, Snare, HiTimpani...)
#     --kit-base N       the key of a Genny drum kit's first sample (default 36: the kit's samples follow chromatically from it)
#     --psg-vol N        the SMPS volume (0 loudest, 15 silent) of a PSG channel with no PSG preset to read it from (default 8, Metropolis' PSG2)
#     --loop-at B:S:T    where the song loops back to, FL's position (bar:beat:tick, from 1:01:00 at the start; default the start)
#     --octave N         octaves added to every pitched note (default 1: the driver plays the key FL shows an octave below it)
#     --keep-tails LIST  channels (like PSG1,PSG2,FM1,DAC) whose notes that sound across the loop point play out past it in every pass (a re-attacked tail at
#                        each loop start). Any other channel plays such a note out on the first pass only: its loop starts after the tail and the later
#                        passes rest where it was
#     --trim-end         the song ends where its last note ends (to the nearest beat), not at the end of the bar: no silence before the loop
#     --no-loop          end every track with smpsStop instead of looping the song
#
# It is picky on purpose. What it expects of the project:
#   - Channels named FM1-FM5, PSG1-PSG3 and DAC (other channels are an error). FM channels are Genny (Landon Podbielski's VSTi) in YM2612 mode: the
#     preset the instance has selected becomes the channel's SMPS voice. PSG channels give their notes only (no voice).
#   - DAC: a plugin with banked instruments: a Genny drum kit (sample k is DAC note $81+k, the Sonic kit's order: Kick, Snare, Timpani...), or FPC
#     (each pad's key, and its name or sample file's name, which must say which drum it is: kick.wav, Snare, Timpani...).
#   - A Genny PSG preset's envelope picks the closest SMPS PSG envelope (fTone_01-09) and its level the header volume. A Genny PSG instance
#     in noise mode (PSG3 only) gives its track smpsPSGform: $E7 for SG3 + NOISE (white noise at PSG3's pitch), as Metropolis' PSG3 has.
#   - Channel volume and pan (FL's per-channel settings): the start volume becomes the header's attenuation, its automation smpsAlterVol, and the
#     FM pan the nearest of left, centre and right (smpsPan; PSG and DAC are not panned).
#   - Pitch bends (the pattern's pitch controller, in cents) become tied pieces of the note, each with its detune (smpsAlterNote).
#   - The song is one pattern (the playlist empty), 4/4. Its notes are taken to a grid of the song's tempo (24 or fewer ticks a beat) and each
#     channel is one voice at a time: a note that starts while another sounds ends that one.
# Every guess it cannot make is an error that says what it found.
#
# The FLP format, as FL Studio 26 writes it: a header (format, channel count, PPQ), then events: an id byte, and a byte (ids 0-63), a word (64-127),
# a dword (128-191) or a length-prefixed blob (192-255). Id $AC is a single byte in FL 26 (the only exception the two projects have).
use strict;
use warnings;
use Encode qw(decode);
use Getopt::Long;

my ($label, %dac_override);
my ($kit_base, $no_loop, $psg_vol, $loop_at, $octave, $trim_end, $keep_tails) = (36, 0, 8, undef, 1, 0, '');
GetOptions('label=s' => \$label, 'dac-key=s' => \my @dac_keys, 'kit-base=i' => \$kit_base, 'no-loop' => \$no_loop, 'psg-vol=i' => \$psg_vol, 'loop-at=s' => \$loop_at, 'octave=i' => \$octave, 'trim-end' => \$trim_end, 'keep-tails=s' => \$keep_tails) or die "bad options\n";
my ($in, $out) = @ARGV;
die "usage: flp2smps.pl [options] SONG.flp OUT.jsonc\n" unless $in && $out;
for (@dac_keys) { my ($k, $n) = /^(\d+)=(\w+)$/ or die "--dac-key wants KEY=NAME, not $_\n"; $dac_override{$k} = $n }
($label //= $in) =~ s{.*/|\.flp$}{}g;
$label =~ s/\W/_/g;

# The compiler's DAC names (libparadoxsmps/compiler.c dac_name_lookup), in note order from $81 for the Sonic kit
my @kit_names = qw(Kick Snare Timpani Scratch Clap HiTom VLowClap HiTimpani MidTimpani LowTimpani VLowTimpani MidTom LowTom FloorTom HiClap MidClap LowClap);
my %dac_known = map { lc($_) => $_ } (@kit_names, qw(PsytranceKick PsytranceSnare ReverseCymbal));
my %dac_alias = (tom => 'HiTom', hitom => 'HiTom', bongo => 'VLowClap', lowbongo => 'LowClap', midbongo => 'MidClap', hibongo => 'HiClap',
                 floortimpani => 'VLowTimpani', vlowtimpani => 'VLowTimpani');

sub slurp { open my $h, '<:raw', $_[0] or die "$_[0]: $!\n"; local $/; my $d = <$h>; $d }

# ---- the FLP's events
my $flp = slurp($in);
die "$in: not an FL Studio project\n" unless substr($flp, 0, 4) eq 'FLhd' && substr($flp, 14, 4) eq 'FLdt';
my $ppq = unpack('v', substr($flp, 12, 2));
my (%chan, $cur, $pattern, %notes, %bends, %vols, %pans, $tempo, $playlist_items);
for (my $p = 22; $p < length $flp;) {
    my $id = ord substr($flp, $p++, 1);
    my $v;
    if ($id < 64 || $id == 0xAC) { $v = ord substr($flp, $p, 1); $p += 1 }
    elsif ($id < 128) { $v = unpack('v', substr($flp, $p, 2)); $p += 2 }
    elsif ($id < 192) { $v = unpack('V', substr($flp, $p, 4)); $p += 4 }
    else {
        my ($len, $sh) = (0, 0);
        while (1) { my $b = ord substr($flp, $p++, 1); $len |= ($b & 0x7F) << $sh; $sh += 7; last unless $b & 0x80 }
        $v = substr($flp, $p, $len);
        $p += $len;
    }
    if ($id == 64) { $cur = $chan{$v} = { index => $v } }
    elsif ($id == 201 && $cur) { ($cur->{plugin} = decode('UTF-16LE', $v)) =~ s/\0//g }
    elsif ($id == 203 && $cur) { ($cur->{name} = decode('UTF-16LE', $v)) =~ s/\0//g }
    elsif ($id == 213 && $cur) { $cur->{state} = $v }
    elsif ($id == 65) { $pattern = $v }
    elsif ($id == 156) { $tempo = $v / 1000 }
    elsif ($id == 233) { $playlist_items = length $v }
    elsif ($id == 223) { # (the pattern's controller events: 12 bytes each, the position, the kind (0 volume, 1 pan, 4 pitch in cents), the channel and the value)
        for (my $i = 0; $i + 12 <= length $v; $i += 12) {
            my ($pos, $kind, undef, $ch, undef, $val) = unpack('V C C C C l<', substr($v, $i, 12));
            push @{ $bends{$pattern}{$ch} }, { pos => $pos, cents => $val } if $kind == 4;
            push @{ $vols{$pattern}{$ch} }, { pos => $pos, val => $val } if $kind == 0;
            push @{ $pans{$pattern}{$ch} }, { pos => $pos, val => $val } if $kind == 1;
        }
    }
    elsif ($id == 224) {
        for (my $i = 0; $i < length $v; $i += 24) {
            my ($pos, $flags, $ch, $len, $key) = unpack('V v v V v', substr($v, $i, 16));
            push @{ $notes{$pattern}{$ch} }, { pos => $pos, len => $len, key => $key };
        }
    }
}
die "$in: the song is arranged in the playlist; only a single pattern is supported\n" if $playlist_items;
my @patterns = grep { %{ $notes{$_} } } keys %notes;
die "$in: " . scalar(@patterns) . " patterns have notes; the song must be one pattern\n" unless @patterns == 1;
my $notes = $notes{ $patterns[0] };
my $bends = $bends{ $patterns[0] } // {};
my ($vols, $pans) = ($vols{ $patterns[0] } // {}, $pans{ $patterns[0] } // {});
die "$in: no tempo\n" unless $tempo;

# ---- timing: T ticks a beat (the most of 24, 12, 8, 6, 4 the Sonic 2 tempo can play), a tick is 256/tempo frames
my ($T, $smps_tempo);
for my $t (24, 12, 8, 6, 4) {
    my $tm = int(256 * $tempo * $t / 3600 + 0.5);
    if ($tm <= 255) { ($T, $smps_tempo) = ($t, $tm); last }
}
die "$in: $tempo BPM is too fast\n" unless $T;
sub ticks { int($_[0] * $T / $ppq + 0.5) }
my $main_loop_tick = 0;
if (defined $loop_at) {
    my ($b, $st, $tk) = $loop_at =~ /^(\d+):(\d+):(\d+)$/ or die "--loop-at wants BAR:BEAT:TICK, like 7:01:00\n";
    die "--loop-at: bars and beats count from 1\n" if $b < 1 || $st < 1;
    $main_loop_tick = ticks((($b - 1) * 4 + ($st - 1)) * $ppq + $tk * $ppq / 96);
}

# ---- Genny: the presets in an instance's state, and the one it has selected
sub genny_records {
    my ($st) = @_;
    my $lp = index($st, 'Landon Podbielski');
    die "not a Genny state\n" if $lp < 0;
    my $sel = unpack('V', substr($st, $lp + 0x2E, 4));
    my @r;
    for (my $p = $lp + 0x43; $p < length($st) - 8; $p++) {
        next unless $p == $lp + 0x43 || substr($st, $p - 4, 4) eq "\x00\x00\x80\x3f"; # (each preset ends with its last parameter, 1.0)
        my $nl = unpack('V', substr($st, $p, 4));
        next unless $nl >= 1 && $nl <= 40;
        my $n = substr($st, $p + 4, $nl);
        next unless $n =~ /^[A-Za-z0-9][ -~]*$/;
        push @r, { at => $p, name => $n, data => $p + 4 + $nl };
    }
    $r[$_]{end} = $_ < $#r ? $r[$_ + 1]{at} : length $st for 0 .. $#r;
    die "selected preset $sel is past the " . scalar(@r) . " presets\n" if $sel > $#r;
    return ($r[$sel], $st);
}

# A Genny preset as an SMPS voice. Its parameters are VST values from 0 to 1 at +2: four operator blocks of 14 from 53 (DT, MUL, TL, -, RS, AR, D1R, D2R,
# AM, D1L, RR, ...), feedback at 114, algorithm at 118. TL, AR, D1R, D1L and RR are the other way up (Genny shows levels and speeds). Checked with Genny's
# "Sonic Bass 05", which is Sonic 1's GHZ bass (voice 0 of GHz) but for its carrier's level. The blocks go to the voice's operators 3, 1, 2, 0 (the
# engine's order, Sound.c kRowToArg).
sub genny_voice {
    my ($rec, $st) = @_;
    my @f = unpack('f<122', substr($st, $rec->{data} + 2, 488));
    my $q = sub { my ($x, $max) = @_; my $v = int($x * $max + 0.5); $v < 0 ? 0 : $v > $max ? $max : $v };
    my @ops;
    my @slot = (3, 1, 2, 0);
    for my $k (0 .. 3) {
        my $b = 53 + 14 * $k;
        $ops[ $slot[$k] ] = {
            smpsVcDetune      => $q->($f[$b], 7),
            smpsVcCoarseFreq  => $q->($f[$b + 1], 15),
            smpsVcRateScale   => $q->($f[$b + 4], 3),
            smpsVcAttackRate  => 31 - $q->($f[$b + 5], 31),
            smpsVcAmpMod      => $q->($f[$b + 8], 1),
            smpsVcDecayRate1  => 31 - $q->($f[$b + 6], 31),
            smpsVcDecayRate2  => $q->($f[$b + 7], 31),
            smpsVcDecayLevel  => 15 - $q->($f[$b + 9], 15),
            smpsVcReleaseRate => 15 - $q->($f[$b + 10], 15),
            smpsVcTotalLevel  => 127 - $q->($f[$b + 2], 127),
        };
    }
    return { alg => $q->($f[118], 7), fb => $q->($f[114], 7), ops => \@ops, name => $rec->{name} };
}

# A Genny drum kit: its samples (with their rates), in order
sub genny_kit {
    my ($rec, $st) = @_;
    my @s;
    for (my $p = $rec->{data}; $p < $rec->{end} - 13; $p++) {
        my ($l1, $fl, $rate, $l2) = unpack('V C V V', substr($st, $p, 13));
        next unless $l1 == $l2 && $l1 > 16 && $l1 < 400000 && $rate >= 2000 && $rate <= 50000;
        push @s, $rate;
        $p += 12 + $l1;
        $p = $rec->{end} if $rate == 44100; # (the kit's extras at 44.1 kHz come last)
    }
    return \@s;
}

# FPC: each pad's key and the names that say which drum it is (its own and its sample files')
sub fpc_pads {
    my ($st) = @_;
    my %pads;
    my $walk;
    $walk = sub {
        my ($from, $to, $pad) = @_;
        for (my $p = $from; $p + 12 <= $to;) {
            my ($tag, $len) = unpack('V Q<', substr($st, $p, 12));
            last if $p + 12 + $len > $to;
            my $v = substr($st, $p + 12, $len);
            if ($tag == 2) { my $pd = {}; $walk->($p + 12, $p + 12 + $len, $pd); $pads{ $pd->{key} } = $pd if defined $pd->{key} }
            elsif ($tag == 0x64 && $pad) { $pad->{key} = (unpack('V*', $v))[3] }
            elsif ($tag == 0x65 && $pad) { ($pad->{name} = decode('UTF-16LE', $v)) =~ s/\0//g }
            elsif ($tag == 0x69 && $pad) { my $s = decode('UTF-16LE', $v); push @{ $pad->{files} }, $1 if $s =~ /([^\\\/]+)\.wav/i }
            $p += 12 + $len;
        }
    };
    $walk->(0x10, length $st);
    return \%pads;
}
sub dac_name_for {
    for my $cand (@_) {
        next unless defined $cand;
        (my $k = lc $cand) =~ s/[^a-z0-9]//g;
        $k =~ s/\d+$//;
        return $dac_known{$k} if $dac_known{$k};
        return $dac_alias{$k} if $dac_alias{$k};
    }
    return undef;
}

# ---- the channels
my %by_name;
for my $c (values %chan) {
    my $n = $c->{name} // '';
    die "$in: channel $c->{index} is named '$n'; channels must be FM1-FM5, PSG1-PSG3 or DAC\n" unless $n =~ /^(FM[1-5]|PSG[1-3]|DAC)$/;
    die "$in: two channels are named $n\n" if $by_name{$n};
    $by_name{$n} = $c;
}
for my $c (values %chan) { $c->{notes} = $notes->{ $c->{index} } // []; $c->{bends} = $bends->{ $c->{index} } // []; $c->{vols} = $vols->{ $c->{index} } // []; $c->{pans} = $pans->{ $c->{index} } // [] }

my (@voices, %voice_of);
for my $n (sort grep { /^FM/ } keys %by_name) {
    my $c = $by_name{$n};
    die "$in: $n is not Genny (it is '" . ($c->{plugin} // '?') . "')\n" unless ($c->{state} // '') =~ /Landon Podbielski/;
    my ($rec, $st) = eval { genny_records($c->{state}) } or die "$in: $n: $@";
    my $v = genny_voice($rec, $st);
    $voice_of{$n} = scalar @voices;
    push @voices, $v;
    printf STDERR "%-4s voice %d: Genny preset '%s' (alg %d, fb %d)\n", $n, $voice_of{$n}, $v->{name}, $v->{alg}, $v->{fb};
}

# PSG envelopes. A Genny PSG preset keeps its volume envelope in its first operator block (TL, AR, D1R, D2R, D1L, RR as an FM operator's); it is
# run through the YM2612's envelope timing frame by frame (17,756 envelope clocks a second: a rate r steps the attenuation every 2^(11-r/4) clocks,
# (4 + r%4)/4 of a step each time; 1,024 steps are 96 dB), and the closest of the engine's envelopes (ParadoxEngine/res/PSG/psg1-9, fTone_01-09:
# per-frame volume offsets, $80 holds) is the track's; its TL is the header's PSG volume (a PSG step is 2 dB)
my $psg_env_dir = do { (my $d = __FILE__) =~ s{[^/]*$}{}; "$d../../res/PSG" };
my @psg_env;
for my $i (1 .. 9) { my $b = slurp("$psg_env_dir/psg$i"); my @v; for (unpack('C*', $b)) { last if $_ == 0x80; push @v, $_ > 127 ? $_ - 256 : $_ } push @psg_env, \@v }
sub ym_steps_per_frame {
    my ($r) = @_;
    return 0 if $r < 4;
    $r = 63 if $r > 63;
    my $inc = (4 + ($r & 3)) / 4;
    my $per = $r < 48 ? $inc / 2**(11 - int($r / 4)) : $inc * 2**(int($r / 4) - 12);
    return $per * 17756 / 60;
}
sub genny_psg_env {
    my ($rec, $st) = @_;
    my @f = unpack('f<122', substr($st, $rec->{data} + 2, 488));
    my $q = sub { my ($x, $max) = @_; my $v = int($x * $max + 0.5); $v < 0 ? 0 : $v > $max ? $max : $v };
    my $tl = 127 - $q->($f[55], 127);
    my ($ar, $d1r, $d2r, $dl) = (31 - $q->($f[58], 31), 31 - $q->($f[59], 31), $q->($f[60], 31), 15 - $q->($f[62], 15));
    my ($att, $phase, @curve) = (1023, 'a');
    for my $fr (0 .. 31) {
        if ($phase eq 'a') { if ($ar >= 31) { $att = 0 } else { $att -= 8 * ym_steps_per_frame(2 * $ar) } if ($att <= 0) { $att = 0; $phase = 'd' } }
        elsif ($phase eq 'd') { $att += ym_steps_per_frame(2 * $d1r); if ($att >= $dl * 32) { $att = $dl * 32; $phase = 's' } }
        else { $att += ym_steps_per_frame(2 * $d2r) }
        $att = 1023 if $att > 1023;
        my $u = int($att * 0.09375 / 2 + 0.5);
        push @curve, $u > 15 ? 15 : $u;
    }
    my ($best, $best_err) = (0, 0);
    $best_err += $_ * $_ for @curve;
    for my $i (0 .. $#psg_env) {
        my $e = $psg_env[$i];
        my $err = 0;
        for my $fr (0 .. $#curve) { my $v = @$e ? $e->[ $fr < @$e ? $fr : $#$e ] : 0; $v = 15 if $v > 15; $err += ($curve[$fr] - $v)**2 }
        ($best, $best_err) = ($i + 1, $err) if $err < $best_err;
    }
    my $vol = int($tl * 0.75 / 2 + 0.5);
    return ($best, $vol > 15 ? 15 : $vol, \@f);
}

# PSG noise: a Genny instance in noise mode (the instance's own settings, ahead of its presets: value 21 of them is the noise switch; 18-20 are
# the three tone channels) makes its track a noise track, as Metropolis' PSG3 is: smpsPSGform $E7, white noise at the pitch of PSG3's notes
my (%noise, %psg_tone);
for my $n (sort grep { /^PSG/ } keys %by_name) {
    my $c = $by_name{$n};
    next unless ($c->{state} // '') =~ /Landon Podbielski/;
    my $st = $c->{state};
    my $lp = index($st, 'Landon Podbielski');
    my $nl = unpack('V', substr($st, $lp + 0x43, 4));
    my @set = unpack('f<22', substr($st, $lp + 0x43 + 4 + $nl + 2, 88));
    my ($rec, $st2) = genny_records($st);
    my ($env, $vol, $f) = genny_psg_env($rec, $st2);
    # (a PSG preset leaves operators 2-4 as Genny's blank ones; an FM preset selected on a PSG channel says nothing about the PSG's envelope)
    my $psg_preset = !grep { $f->[ 53 + 14 * $_ + 2 ] != 1 || $f->[ 53 + 14 * $_ + 5 ] != 1 } 1 .. 3;
    ($env, $vol) = (0, $psg_vol) unless $psg_preset;
    $psg_tone{$n} = [ $env, $vol ];
    printf STDERR "%-4s Genny preset '%s'%s: %s, volume %d\n", $n, $rec->{name}, $psg_preset ? '' : ' (an FM preset: no PSG level or envelope in it, so --psg-vol)', $env ? sprintf('fTone_%02X', $env) : 'no envelope', $vol;
    next unless $set[21] > 0.5;
    die "$in: $n is in noise mode; only PSG3 can be the noise channel\n" unless $n eq 'PSG3';
    # (SG3 + NOISE: the noise runs at tone 3's frequency, so PSG3's notes pitch it, $E3 periodic or $E7 white; noise alone has a fixed rate, $E0-$E2 or $E4-$E6)
    my $white = $f->[116] > 0.5;
    my $form = $set[20] > 0.5 ? ($white ? 0xE7 : 0xE3) : (($white ? 0xE4 : 0xE0) + int($f->[115] * 3 + 0.5));
    $noise{$n} = $form;
    printf STDERR "$n  noise mode (smpsPSGform \$%02X)\n", $form;
}

my %dac_of_key;
if (my $c = $by_name{DAC}) {
    my %used = map { $_->{key} => 1 } @{ $c->{notes} };
    if (($c->{state} // '') =~ /Landon Podbielski/) {
        my ($rec, $st) = genny_records($c->{state});
        my $kit = genny_kit($rec, $st);
        printf STDERR "DAC  Genny drum kit '%s', %d samples from key %d\n", $rec->{name}, scalar @$kit, $kit_base;
        for my $k (keys %used) { my $i = $k - $kit_base; $dac_of_key{$k} = $kit_names[$i] if $i >= 0 && $i < @kit_names && $i < @$kit }
    } elsif (($c->{plugin} // '') eq 'FPC') {
        my $pads = fpc_pads($c->{state});
        for my $k (keys %used) {
            my $pd = $pads->{$k} or next;
            $dac_of_key{$k} = dac_name_for(@{ $pd->{files} // [] }, $pd->{name});
            printf STDERR "DAC  FPC key %d: pad '%s' (%s) -> %s\n", $k, $pd->{name} // '', join(', ', @{ $pd->{files} // [] }), $dac_of_key{$k} // '?';
        }
    } else {
        die "$in: the DAC channel is '" . ($c->{plugin} // '?') . "'; it must be Genny (a drum kit) or FPC\n";
    }
    $dac_of_key{$_} = $dac_override{$_} for keys %dac_override;
    my @bad = grep { !$dac_of_key{$_} } sort { $a <=> $b } keys %used;
    die "$in: the DAC plays keys with no drum the converter knows: @bad (give them with --dac-key KEY=NAME)\n" if @bad;
    for (values %dac_of_key) { die "$in: '$_' is not a DAC name the compiler knows\n" unless $dac_known{ lc $_ } }
}

# ---- the tracks
my $song_end = 0;
for my $c (values %chan) { for (@{ $c->{notes} }) { my $e = ticks($_->{pos} + $_->{len}); $song_end = $e if $e > $song_end } }
my $bar = 4 * $T;
$song_end = $trim_end ? int($song_end / $T + 0.5) * $T : int(($song_end + $bar - 1) / $bar) * $bar;

my @NOTE = qw(C Cs D Ds E F Fs G Gs A As B);
sub note_name { my ($m) = @_; my $i = $m - 12; die "key $m is below C0\n" if $i < 0; $NOTE[ $i % 12 ] . int($i / 12) }
sub hx { sprintf('0x%X', $_[0]) }

# Pitch bends: SMPS has no bend, so a note is cut where the bend changes and each piece is tied to the last (smpsNoAttack) with its own detune
# (smpsAlterNote), the F-number (FM) or period (PSG) difference of the bend from the note, from the engine's own tables (Sound.c)
my @FM_FNUM = (0x25E, 0x284, 0x2AB, 0x2D3, 0x2FE, 0x32D, 0x35C, 0x38F, 0x3C5, 0x3FF, 0x43C, 0x47C);
my @PSG_PERIOD = (0x356, 0x326, 0x2F9, 0x2CE, 0x2A5, 0x280, 0x25C, 0x23A, 0x21A, 0x1FB, 0x1DF, 0x1C4, 0x1AB, 0x193, 0x17D, 0x167, 0x153, 0x140,
    0x12E, 0x11D, 0x10D, 0x0FE, 0x0EF, 0x0E2, 0x0D6, 0x0C9, 0x0BE, 0x0B4, 0x0A9, 0x0A0, 0x097, 0x08F, 0x087, 0x07F, 0x078, 0x071, 0x06B, 0x065,
    0x05F, 0x05A, 0x055, 0x050, 0x04B, 0x047, 0x043, 0x040, 0x03C, 0x039, 0x036, 0x033, 0x030, 0x02D, 0x02B, 0x028, 0x026, 0x024, 0x022, 0x020,
    0x01F, 0x01D, 0x01B, 0x01A, 0x018, 0x017, 0x016, 0x015, 0x013, 0x012, 0x011);
my $bend_clamped = 0;
sub detune_for {
    my ($kind, $key, $cents) = @_;
    return 0 if !$cents || $kind eq 'DAC';
    my $d;
    if ($kind eq 'FM') { my $f = $FM_FNUM[ ($key - 12 + 1) % 12 ]; $d = $f * (2**($cents / 1200) - 1) }
    else { my $i = $key - 48; $i = 0 if $i < 0; $i = $#PSG_PERIOD if $i > $#PSG_PERIOD; my $pr = $PSG_PERIOD[$i]; $d = $pr / 2**($cents / 1200) - $pr }
    $d = int($d + ($d < 0 ? -0.5 : 0.5));
    if ($d > 127) { $d = 127; $bend_clamped++ } elsif ($d < -128) { $d = -128; $bend_clamped++ }
    return $d;
}

# Volume and pan are channel settings in FL (controller events 0 and 1, where a channel's setting at the start is its first event; 12800 is the
# top of the knob, 12700 the default and 6400 the pan's centre). The volume is turned into SMPS attenuation (FL's the other way up): its level in dB,
# 0.75 dB a step on FM (the header's volume, then smpsAlterVol for the changes) and 2 dB on PSG. The pan (FM only: the PSG is mono on the Genesis and
# the DAC has the song's) is taken to the nearest of left, centre and right, written as smpsPan where it changes.
sub att_steps {
    my ($v, $kind) = @_;
    my $max = $kind eq 'PSG' ? 15 : 127;
    return $max if $v <= 0;
    my $db = -20 * log(($v > 12700 ? 12700 : $v) / 12700) / log(10);
    my $n = int($db / ($kind eq 'PSG' ? 2 : 0.75) + 0.5);
    return $n > $max ? $max : $n;
}
sub pan_class { my ($v) = @_; $v < 6400 - 2133 ? 'panLeft' : $v > 6400 + 2133 ? 'panRight' : 'panCenter' }
sub setting_events {   # the events of one setting as [tick, value], those at tick 0 folded into the start value
    my ($evs, $default) = @_;
    my ($start, @later) = ($default);
    for my $e (sort { $a->{pos} <=> $b->{pos} } @$evs) {
        my $tk = ticks($e->{pos});
        if ($tk <= 0) { $start = $e->{val} }
        else { pop @later if @later && $later[-1][0] == $tk; push @later, [ $tk, $e->{val} ] }
    }
    return ($start, \@later);
}
sub channel_start {   # (the volume in SMPS steps and the pan class a channel starts with)
    my ($name, $kind) = @_;
    my $c = $by_name{$name} or return (0, 'panCenter');
    my ($v) = setting_events($c->{vols}, 12700);
    my ($pn) = setting_events($c->{pans}, 6400);
    return (att_steps($v, $kind), pan_class($pn));
}

sub track {
    my ($name, $kind) = @_;
    my $c = $by_name{$name};
    my @ev = sort { $a->{pos} <=> $b->{pos} || $b->{key} <=> $a->{key} } @{ $c->{notes} };
    my @out;
    my $t = 0;
    my $loop_tick = $main_loop_tick;   # (this track's loop start: the loop point, or after the tail of a note across it that plays on the first pass only)
    my $tail_pad = 0;
    if ($main_loop_tick > 0 && $kind ne 'DAC' && !grep { $_ eq $name } split /,/, $keep_tails) {
        my $max = $main_loop_tick;
        for my $i (0 .. $#ev) {
            my $s0 = ticks($ev[$i]{pos});
            next if $s0 >= $song_end;
            my $e0 = ticks($ev[$i]{pos} + $ev[$i]{len});
            $e0 = $song_end if $e0 > $song_end;
            if ($i < $#ev) { my $ns = ticks($ev[$i + 1]{pos}); $e0 = $ns if $ns < $e0 && $ns > $s0 }
            $max = $e0 if $s0 < $main_loop_tick && $e0 > $max;
        }
        ($loop_tick, $tail_pad) = ($max, $max - $main_loop_tick);
        printf STDERR "%-4s a note across the loop point plays out on the first pass only (to tick %d, %d past it)\n", $name, $max, $tail_pad if $tail_pad;
    }
    my @bend;   # (the bend at each tick where it changes: the last of the events that land on the same tick)
    for my $b (sort { $a->{pos} <=> $b->{pos} } @{ $c->{bends} }) { my $bt = ticks($b->{pos}); pop @bend if @bend && $bend[-1][0] == $bt; push @bend, [ $bt, $b->{cents} ] }
    my $bend_at = sub { my ($tk) = @_; my $v = 0; for (@bend) { last if $_->[0] > $tk; $v = $_->[1] } $v };
    my $detune = 0;
    # the volume and pan changes after the start, in tick order: [tick, 'vol', steps] or [tick, 'pan', class]
    my @flags;
    my ($cur_att, $cur_pan) = channel_start($name, $kind);
    if ($kind ne 'DAC') {
        my (undef, $vl) = setting_events($c->{vols}, 12700);
        push @flags, [ $_->[0], 'vol', att_steps($_->[1], $kind) ] for @$vl;
        if ($kind eq 'FM') { my (undef, $pl) = setting_events($c->{pans}, 6400); push @flags, [ $_->[0], 'pan', pan_class($_->[1]) ] for @$pl }
        @flags = sort { $a->[0] <=> $b->[0] } @flags;
    }
    my $nflags = @flags;
    my $flush = sub {
        my ($tick) = @_;
        while (@flags && $flags[0][0] <= $tick) {
            my $f = shift @flags;
            if ($f->[1] eq 'vol') { my $d = $f->[2] - $cur_att; push @out, { smpsAlterVol => hx($d & 0xFF) } if $d; $cur_att = $f->[2] }
            elsif ($f->[2] ne $cur_pan) { push @out, { smpsPan => [ $f->[2], '0x0' ] }; $cur_pan = $f->[2] }
        }
    };
    my @flag_ticks = map { $_->[0] } @flags;
    push @flag_ticks, $loop_tick if $loop_tick > 0;
    my ($marker_at, $loop_att, $loop_pan, $loop_detune);
    my $mark = sub {   # the loop's start: the state it will be restored to at the end
        my ($tick) = @_;
        return unless $loop_tick > 0 && $tick == $loop_tick && !$marker_at;
        $flush->($tick);
        push @out, { __loop => 1 };
        $marker_at = 1;
        ($loop_att, $loop_pan, $loop_detune) = ($cur_att, $cur_pan, $detune);
    };
    my $rest = sub {
        my ($from, $to) = @_;
        my @cuts = ($from, (grep { $_ > $from && $_ < $to } @flag_ticks), $to);
        for my $k (0 .. $#cuts - 1) {
            $mark->($cuts[$k]);
            $flush->($cuts[$k]);
            my $len = $cuts[$k + 1] - $cuts[$k];
            while ($len > 0) { my $d = $len > 0x7F ? 0x7F : $len; push @out, { note => 'Rst', duration => hx($d) }; $len -= $d }
        }
    };
    my $overlaps = 0;
    for my $i (0 .. $#ev) {
        my $s = ticks($ev[$i]{pos});
        my $e = ticks($ev[$i]{pos} + $ev[$i]{len});
        next if $s >= $song_end;
        $e = $song_end if $e > $song_end;
        next if $s < $t; # (a second note at the same time: the first, which is the highest, is kept)
        if ($i < $#ev) { my $ns = ticks($ev[$i + 1]{pos}); if ($ns < $e && $ns > $s) { $e = $ns; $overlaps++ } }
        $e = $s + 1 if $e <= $s;
        $rest->($t, $s);
        my $key = $ev[$i]{key} + ($kind eq 'DAC' ? 0 : 12 * $octave);
        my $n = $kind eq 'DAC' ? $dac_of_key{ $ev[$i]{key} } : note_name($key);
        my %cut = map { $_ => 1 } grep { $_ > $s && $_ < $e } ((map { $_->[0] } @bend), @flag_ticks);
        my @cuts = ($s, (sort { $a <=> $b } keys %cut), $e);
        my $first = 1;
        for my $k (0 .. $#cuts - 1) {
            if ($loop_tick > 0 && $cuts[$k] == $loop_tick && !$marker_at) { $mark->($cuts[$k]); $first = 1 }
            $flush->($cuts[$k]);
            my $dt = detune_for($kind, $key, $bend_at->($cuts[$k]));
            if ($dt != $detune) { push @out, { smpsAlterNote => hx($dt & 0xFF) }; $detune = $dt }
            my $len = $cuts[$k + 1] - $cuts[$k];
            while ($len > 0) {
                my $d = $len > 0x7F ? 0x7F : $len;
                if ($first) { push @out, { note => $n, duration => hx($d) } }
                else { push @out, 'smpsNoAttack', { note => $n, duration => hx($d) } }
                $first = 0;
                $len -= $d;
            }
        }
        $t = $e;
    }
    $rest->($t, $song_end);
    { my $want = $marker_at ? $loop_detune : 0; push @out, { smpsAlterNote => hx($want & 0xFF) } if $detune != $want } # (the loop starts as it was left)
    $rest->($song_end, $song_end + $tail_pad) if $tail_pad; # (the first pass' tail window, silent in every later pass)
    $mark->($loop_tick) if $loop_tick >= $song_end; # (a loop past the last note: everything is the intro)
    my ($start_att, $start_pan) = channel_start($name, $kind);
    ($start_att, $start_pan) = ($loop_att, $loop_pan) if $marker_at;
    if ($kind ne 'DAC') { # (and with the loop's start volume and pan again)
        my $d = $start_att - $cur_att; push @out, { smpsAlterVol => hx($d & 0xFF) } if $d;
        push @out, { smpsPan => [ $start_pan, '0x0' ] } if $kind eq 'FM' && $start_pan ne $cur_pan;
    }
    printf STDERR "%-4s %d notes%s%s%s\n", $name, scalar @ev, $overlaps ? ", $overlaps cut short by the next" : '', @bend ? ", " . scalar(@bend) . " pitch bend steps" : '', $nflags ? ", $nflags volume/pan changes" : '';
    my @setup;
    my ($sa, $sp) = channel_start($name, $kind);
    push @setup, { smpsPan => [ $sp, '0x0' ] } if $kind eq 'FM';
    push @setup, { smpsSetvoice => hx($voice_of{$name}) } if $kind eq 'FM';
    push @setup, { smpsPSGform => hx($noise{$name}) } if $noise{$name};
    my @intro;
    if ($marker_at) { my $i = 0; $i++ until ref $out[$i] eq 'HASH' && $out[$i]{__loop}; @intro = splice(@out, 0, $i + 1); pop @intro }
    return [ @setup, @intro, $no_loop ? (@out, 'smpsStop') : ({ smpsJump => \@out }) ];
}

my (%playlist, @header);
push @header, { smpsHeaderStartSong => ['0x2', '0x1'] }, { smpsHeaderVoice => ["${label}_Voices"] };
my @fm = grep { $by_name{$_} } map { "FM$_" } 1 .. 5;
my @psg = grep { $by_name{$_} } map { "PSG$_" } 1 .. 3;
push @header, { smpsHeaderChan => [ hx(@fm + 1), hx(scalar @psg) ] }, { smpsHeaderTempo => [ '0x1', hx($smps_tempo) ] };
my $dac_label = "${label}_DAC";
push @header, { smpsHeaderDAC => [$dac_label] };
$playlist{$dac_label} = $by_name{DAC} ? track('DAC', 'DAC') : [ { smpsJump => [ { note => 'Rst', duration => hx(0x7F) } ] } ];
for my $n (@fm) { my ($att) = channel_start($n, 'FM'); push @header, { smpsHeaderFM => [ "${label}_$n", '0x0', hx($att) ] }; $playlist{"${label}_$n"} = track($n, 'FM') }
# (PSG notes are written as FM's, a key's octave from C0 at MIDI 12; the PSG table starts three octaves higher, so the header takes them down 36)
for my $n (@psg) { my ($env, $vol) = @{ $psg_tone{$n} // [ 0, 0 ] }; my ($att) = channel_start($n, 'PSG'); $vol += $att; $vol = 15 if $vol > 15; push @header, { smpsHeaderPSG => [ "${label}_$n", '0xDC', hx($vol), '0x0', $env ? sprintf('fTone_%02X', $env) : '0x0' ] }; $playlist{"${label}_$n"} = track($n, 'PSG') }

my @voice_json = map {
    my $v = $_;
    { smpsVcAlgorithm => hx($v->{alg}), smpsVcFeedback => hx($v->{fb}), smpsVcUnusedBits => '0x0',
      operators => [ map { my $o = $_; +{ map { ($_ => hx($o->{$_})) } qw(smpsVcDetune smpsVcCoarseFreq smpsVcRateScale smpsVcAttackRate smpsVcAmpMod
                                                                            smpsVcDecayRate1 smpsVcDecayRate2 smpsVcDecayLevel smpsVcReleaseRate smpsVcTotalLevel) } } @{ $v->{ops} } ] }
} @voices;

# ---- JSON out (two-space indent, as the converted songs are; keys in a fixed order)
my @key_order = qw(header voices SMPSplaylist smpsVcAlgorithm smpsVcFeedback smpsVcUnusedBits operators smpsVcDetune smpsVcCoarseFreq smpsVcRateScale
                   smpsVcAttackRate smpsVcAmpMod smpsVcDecayRate1 smpsVcDecayRate2 smpsVcDecayLevel smpsVcReleaseRate smpsVcTotalLevel note tie duration smpsAlterNote smpsAlterVol smpsPan);
my %rank;
@rank{@key_order} = 0 .. $#key_order;
sub js {
    my ($x, $ind) = @_;
    my $pad = '  ' x ($ind + 1);
    my $end = '  ' x $ind;
    if (ref $x eq 'HASH') {
        my @k = sort { ($rank{$a} // 999) <=> ($rank{$b} // 999) || $a cmp $b } keys %$x;
        return '{}' unless @k;
        return "{\n" . join(",\n", map { "$pad\"$_\": " . js($x->{$_}, $ind + 1) } @k) . "\n$end}";
    }
    if (ref $x eq 'ARRAY') { return '[]' unless @$x; return "[\n" . join(",\n", map { $pad . js($_, $ind + 1) } @$x) . "\n$end]" }
    if (ref $x eq 'SCALAR') { return $$x ? 'true' : 'false' }
    return "\"$x\"";
}
my %pl_sorted = %playlist;
my $doc = "{\n" . '  "header": ' . js(\@header, 1) . ",\n" . '  "voices": ' . js(\@voice_json, 1) . ",\n" . '  "SMPSplaylist": ' . js(\%pl_sorted, 1) . "\n}\n";
open my $o, '>:raw', $out or die "$out: $!\n";
print $o $doc;
close $o;
printf STDERR "warning: %d bend steps were past the detune's reach (a byte) and are clamped\n", $bend_clamped if $bend_clamped;
printf STDERR "%s: %.1f BPM, %d ticks a beat (tempo \$%02X), %d bars\n", $out, $tempo, $T, $smps_tempo, $song_end / $bar;
