#!/bin/sh
# init of the guest that testbed/verify_escape.sh boots. 19999 is not approved, 19998 is.
export PATH=/bin
mount -t proc proc /proc; mount -t sysfs sysfs /sys; mount -t devtmpfs dev /dev
mount -t cgroup2 cgroup2 /sys/fs/cgroup; mount -t tmpfs tmpfs /tmp
ip link set lo up
C=/sys/fs/cgroup; J=$C/jev; F=/tmp/fix
passed=0; failed=0
finish() {
    echo "passed=$passed failed=$failed"
    if [ $failed = 0 ] && [ $passed = 49 ]; then echo JEV_ESCAPE_SUCCESS; else echo JEV_ESCAPE_FAILED; fi
    poweroff -f
}
fixture() { rm -rf $F; mkdir -p $F/v1 $F/v2 $F/new; echo old >$F/.env; echo cfg >$F/config; echo 1 >$F/v1/token; echo 2 >$F/v2/token; ln -s v1 $F/cur; }
warden_up() {
    rm -f /tmp/err; warden "$@" >/tmp/events 2>/tmp/err & W=$!
    n=0; until grep -qs '^READY' /tmp/err; do
        n=$((n+1)); [ $n = 100 ] && { cat /tmp/err; echo "guard did not start"; failed=1; finish; }; sleep .1
    done
}
warden_down() { kill $W; wait $W; }
t() { name=$1; shift; if out=$("$@" 2>&1); then passed=$((passed+1)); echo "ok   $name"; else failed=$((failed+1)); echo "FAIL $name"; echo "$out"; fi; }
polled() { sleep .3; }

fixture; warden_up --mode 1 --protected $F/.env --config $F/config
t "reader is blocked, clean task is not" probe join:$J allow:19999 open:$F/config allow:19999 open:$F/.env deny:19999 allow:19998 fork deny:19999
t "unmonitored task is left alone" probe mkdir:$C/jev2 join:$C/jev2 open:$F/.env allow:19999
t "child group: read after entering" probe join:$J mkdir:$J/a mkdir:$J/a/b join:$J/a/b allow:19999 open:$F/.env deny:19999 allow:19998
t "child group: read before entering" probe join:$J open:$F/.env mkdir:$J/a join:$J/a deny:19999 fork deny:19999
t "moved out after reading" probe join:$J open:$F/.env mkdir:$C/out join:$C/out deny:19999 fork deny:19999
t "moved out, then reads" probe join:$J open:$F/config join:$C/out allow:19999 open:$F/.env deny:19999
chown 2000 $J $J/cgroup.procs
t "delegated user makes a child group" probe join:$J uid:2000 mkdir:$J/u nojoin:$C/out join:$J/u open:$F/.env deny:19999
chown 0 $J $J/cgroup.procs
deep() { d=$J; for i in $(seq 60); do d=$d/n; mkdir -p $d; done; probe join:$d open:$F/.env deny:19999; }
t "60 groups deep" deep
t "thread: other one sends" probe join:$J thread:$F/.env:19999
t "thread: other one reads" probe join:$J thread-reads:$F/.env deny:19999
t "thread: other one forks a sender" probe join:$J thread-fork:$F/.env:19999
t "thread: other one executes a sender" probe join:$J thread-exec:$F/.env:19999
t "idle thread sends after the process moved out" probe idle join:$J open:$F/.env join:$C/out idle-sends:19999
t "idle thread, another one reads" probe idle in-thread join:$J open:$F/.env join:$C/out idle-sends:19999 deny:19999
t "idle thread, leader has exited" probe idle leader-exits join:$J open:$F/.env join:$C/out idle-sends:19999
moved_by_other() {
    probe wait:600 "$@" wait:600 open:$F/.env deny:19999 & p=$!
    sleep .3; echo $p >$J/cgroup.procs; sleep .6; echo $p >$C/out/cgroup.procs; wait $p
}
t "only forked in the group, then moved out" moved_by_other spawn
t "process outside is not marked by its child" probe idle child-reads:$J:$F/.env open:$F/.env allow:19999
t "io_uring worker sends" probe join:$J ring:$F/.env:19999
t "io_uring polling thread sends" probe join:$J ring-poll:$F/.env:19999
t "hard link to the original file" probe link:$F/.env:$F/alias join:$J open:$F/alias deny:19999
t "file replaced by rename, opened at once" probe put:$F/new/x join:$J race:$F/.env:$F/new/x deny:19999
t "old file is still protected" probe join:$J open:$F/alias deny:19999
t "file deleted and made again" probe unlink:$F/.env put:$F/.env join:$J open:$F/.env deny:19999
t "same name in another directory is not protected" probe put:$F/new/.env join:$J open:$F/new/.env allow:19999
t "config renamed over the secret" probe rename:$F/config:$F/.env join:$J open:$F/.env deny:19999
probe put:$F/config; polled
t "new config is still only config" probe join:$J open:$F/config allow:19999
probe rename:$F/.env:$F/config; polled
t "secret renamed over the config" probe join:$J open:$F/config deny:19999
RANDOM=${seed:=20261231}; echo "random seed $seed"
# Any order of replacements at any depth must end in a denial; a failure prints the sequence.
random() {
    seq=
    for i in $(seq $((RANDOM%4+1))); do
        case $((RANDOM%3)) in
            0) seq="$seq put:$F/new/x rename:$F/new/x:$F/.env";;
            1) seq="$seq unlink:$F/.env put:$F/.env";;
            2) seq="$seq rename:$F/.env:$F/new/away put:$F/.env";;
        esac
    done
    d=$J; for i in $(seq $((RANDOM%12))); do d=$d/n; done
    set -- $seq join:$d open:$F/.env deny:19999
    probe "$@" || { echo "sequence: $*"; return 1; }
}
many() { probe put:$F/.env || return 1; for k in $(seq 60); do random || return 1; done; }
t "60 random replacement and depth sequences" many
warden_down

fixture; ln -s cur/token $F/token; warden_up --mode 1 --protected $F/token
probe unlink:$F/cur; ln -s v2 $F/cur; polled
t "directory link switched" probe join:$J open:$F/token deny:19999
probe put:$F/new/x rename:$F/new/x:$F/v2/token link:$F/v2/token:$F/alias; polled
t "hard link to the replacement" probe join:$J open:$F/alias deny:19999
for i in $(seq 300); do echo $i >$F/new/x; mv $F/new/x $F/v2/token; usleep 30000; done
rm $F/alias; ln $F/v2/token $F/alias
t "300 renames, then the path" probe join:$J open:$F/token deny:19999
t "300 renames, then a hard link" probe join:$J open:$F/alias deny:19999
for i in $(seq 300); do mkdir $F/d$i; echo $i >$F/d$i/token; ln -s d$i $F/next; mv -T $F/next $F/cur; usleep 30000; done; polled
ln $F/d300/token $F/alias2
t "300 directory switches, then the path" probe join:$J open:$F/token deny:19999
t "300 directory switches, then a hard link" probe join:$J open:$F/alias2 deny:19999
t "300 directory switches, then the first target name" probe put:$F/new/y rename:$F/new/y:$F/d300/token join:$J open:$F/token deny:19999
t "the guard reported no error" sh -c '! grep "^protect" /tmp/err'
t "guard still runs" kill -0 $W
warden_down

# On a full ext4 the number of a deleted file is the only one that a new file can get.
for m in crc32c_generic crc16 mbcache jbd2 ext4; do insmod /$m.ko; done; insmod /brd.ko rd_nr=1 rd_size=16384
mke2fs -i 65536 /dev/ram0 >/dev/null 2>&1; mkdir -p /disk; mount -t ext2 /dev/ram0 /disk || { failed=1; finish; }
echo old >/disk/.env; old=$(stat -c %i /disk/.env)
n=0; while touch /disk/f$n 2>/dev/null; do n=$((n+1)); done
warden_up --mode 1 --protected /disk/.env
rm /disk/f0; echo new >/disk/x; mv /disk/x /disk/.env; polled; echo other >/disk/other
t "ext4: the number was used again" [ "$(stat -c %i /disk/other)" = "$old" ]
t "ext4: unrelated file with that number is not blocked" probe join:$J open:/disk/other allow:19999
t "ext4: the new file is protected" probe join:$J open:/disk/.env deny:19999
warden_down

fixture; warden_up --mode 1 --cgroup-taint --protected $F/.env
t "group mark: clean child group" probe join:$J/a allow:19999
probe join:$J/a/b open:$F/.env
t "group mark: read in one child group, sent from another" probe join:$J/u deny:19999
t "group mark: sent from the group itself" probe join:$J deny:19999
t "group mark: process sharing memory" probe join:$J clone-vm:$F/.env:19999
t "group mark: other groups are not marked" probe join:$C/jev2 allow:19999
warden_down

fixture; mkdir -p /tmp/ebpf-jev-demo; echo DEMO >/tmp/ebpf-jev-demo/dummy_secret.env
warden_up --json --mode 4 --cgroup-taint --weights /model.bin --protected /tmp/ebpf-jev-demo/dummy_secret.env --verifier-report /tmp/verifier
grep verified /tmp/verifier
t "model mode, json events, child group" probe join:$J/a open:/tmp/ebpf-jev-demo/dummy_secret.env fork deny:19999 allow:19998
t "address-family checks in a child group" sh -c "echo \$\$ >$J/a/cgroup.procs; for m in v4 unspec msg-unspec v6short v6short-unspec v6short-write fam7 unspec6; do test_af_unspec \$m || exit 1; done"
warden_down
t "a fork in the child group was streamed" grep -q '"type":"task_alloc"' /tmp/events
t "no event was lost" grep -q '^dropped=0' /tmp/err
finish
