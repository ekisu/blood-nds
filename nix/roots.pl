#!/usr/bin/env perl
# roots.pl BUNDLE.pem OUT : trusted roots as records a program can search without parsing them:
# u32 certificate size, u16 offset and u16 size of its subject, the certificate, padding to 4.
# A size of 0 ends the list.
use strict;
use warnings;
use MIME::Base64;

my ($pem, $out) = @ARGV;
open my $f, '<', $pem or die "$pem: $!";
my $text = do { local $/; <$f> };
open my $o, '>:raw', $out or die "$out: $!";
my $count = 0;

# The offset of an ASN.1 item's content and of what follows it.
sub item {
    my ($der, $at) = @_;
    my $n = ord substr $der, $at + 1, 1;
    my $start = $at + 2;
    if ($n & 0x80) { my $k = $n & 0x7F; $n = 0; $n = $n << 8 | ord substr $der, $start++, 1 for 1 .. $k }
    return ($start, $start + $n);
}
while ($text =~ /-----BEGIN CERTIFICATE-----(.*?)-----END/sg) {
    my $der = decode_base64($1);
    my ($at) = item($der, 0);    # Certificate
    ($at) = item($der, $at);     # TBSCertificate
    (undef, $at) = item($der, $at) if ord(substr $der, $at, 1) == 0xA0;    # version
    (undef, $at) = item($der, $at) for 1 .. 4;    # serial, algorithm, issuer, validity
    my (undef, $end) = item($der, $at);
    ord(substr $der, $at, 1) == 0x30 or die "certificate $count: no subject";
    print $o pack('Vvv', length $der, $at, $end - $at), $der, "\0" x (-length($der) % 4);
    $count++;
}
print $o pack 'V', 0;
close $o or die;
$count > 50 or die "only $count roots in $pem";
print "$count roots\n";
