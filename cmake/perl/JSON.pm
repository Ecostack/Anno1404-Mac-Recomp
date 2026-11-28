# vkd3d's build generator needs decode_json only. Use Perl's standard-library
# JSON::PP parser rather than installing a separate system-wide JSON package.
package JSON;
use strict;
use warnings;
use Exporter 'import';
use JSON::PP ();
our @EXPORT = qw(decode_json);
sub decode_json { return JSON::PP::decode_json($_[0]); }
1;
