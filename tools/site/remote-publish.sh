# On the web host: swap the staged tree in as the docroot. The server config is checked, never changed.
# Usage: bash -s -- <rev> <sha256 of the server config> <stage dir> <docroot> <backup dir> <server config> [folder to keep]...
set -eu
rev=$1; want=$2; src=$3; www=$4; bak=$5; conf=$6; shift 6
new=$www.new-$rev
test "$(sudo -n sha256sum "$conf" | cut -d' ' -f1)" = "$want"
(cd "$src/files" && sha256sum --quiet -c SHA256SUMS)
test ! -e "$new"; test ! -e "$bak"
owner=$(stat -c %U:%G "$www")
sudo -n cp -a "$www" "$bak"
sudo -n cp -a "$src" "$new"; sudo -n chown -R "$owner" "$new"
sudo -n find "$new" -type d -exec chmod 775 {} +; sudo -n find "$new" -type f -exec chmod 664 {} +
# pages published by hand beside the site's: what the stage has of its own wins
for k; do if [ -d "$www/$k" ] && [ ! -e "$new/$k" ]; then sudo -n cp -a "$www/$k" "$new/$k"; diff -r "$www/$k" "$new/$k"; echo "kept $k"; fi; done
(cd "$new/files" && sha256sum --quiet -c SHA256SUMS)
sudo -n mv "$www" "$www.old-$rev"; sudo -n mv "$new" "$www"
if ! sudo -n nginx -t 2>/dev/null; then sudo -n mv "$www" "$new"; sudo -n mv "$www.old-$rev" "$www"; exit 1; fi
sudo -n rm -rf "$www.old-$rev"
echo published "$rev"; echo "roll back: the tree before it is $bak"
