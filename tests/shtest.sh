echo builtin-ok
X=5
if [ "$X" = "5" ]; then echo if-ok; fi
for i in 1 2 3; do echo loop-$i; done
echo redir > /mnt/x.txt
/mnt/busybox cat /mnt/x.txt
echo pipe-ok | /mnt/busybox cat
mkdir /mnt/d1
cd /mnt
pwd
true
echo "rc=$?"
false
echo "rc2=$?"
echo done-script
