# A verdict is a folder named by the key, with any pictures the test took.
package Verdicts;
use strict;
use warnings;
use Fcntl ':flock';
use File::Copy 'copy';
use File::Path qw(make_path remove_tree);
use File::Temp 'tempdir';

my $dir = ($ENV{XDG_CACHE_HOME} || "$ENV{HOME}/.cache") . '/blood-nds/kept';

# Hold this only while restoring or publishing, never while running tests.
sub lock {
    eval { make_path($dir) };
    open my $lock, '<', $dir or return;
    # If another checkout is busy, run the tests and leave the cache alone.
    flock $lock, LOCK_EX | LOCK_NB or return;
    $lock;
}

sub prune {
    opendir my $dh, $dir or return;
    for my $name (readdir $dh) {
        next unless $name =~ /^(?:rom-|emulated-|new-)/;
        remove_tree("$dir/$name") if -M "$dir/$name" > 7;
    }
}

sub restore {
    my ($key, $prefix) = @_;
    opendir my $dh, "$dir/$key" or return;
    for my $p (grep { /\.png$/ } readdir $dh) {
        copy("$dir/$key/$p", "$prefix$p") or die "cannot restore $prefix$p: $!";
    }
    utime undef, undef, "$dir/$key";
    1;
}

sub save {
    my ($key, $prefix) = @_;
    return if -d "$dir/$key";
    my $new = tempdir('new-XXXXXXXX', DIR => $dir);
    for my $p (glob "$prefix*.png") {
        (my $name = $p) =~ s/^\Q$prefix\E//;
        copy($p, "$new/$name") or return remove_tree($new);
    }
    rename $new, "$dir/$key" or remove_tree($new);
}
1;