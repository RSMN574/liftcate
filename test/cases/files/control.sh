echo start $1 $#
i=0
while [ $i -lt 5 ]; do
  i=$((i+1))
  if [ $i -eq 2 ]; then continue; fi
  if [ $i -eq 4 ]; then
    echo four
  elif [ $i -eq 5 ]; then
    echo five
  else
    echo i=$i
  fi
done
n=0
until [ $n -ge 3 ]; do n=$((n+1)); echo n$n; done
for f in a b "c d"; do echo item $f; done
for f in $(echo x y z); do
  if [ $f = y ]; then break; fi
  echo got $f
done
greet() {
  echo hello $1
  return 3
}
greet nick
echo rc=$?
for a in 1 2; do for b in 3 4; do echo $a$b; done; done
sleep 0.2
echo after sleep
false
echo false rc $?
echo 'print("py", 6*7)' > /tmp/p.py
python /tmp/p.py

echo bg & 
wait
x=0
while true; do x=$((x+1)); if [ $x -gt 2 ]; then break; fi; done
echo x=$x
if true; then :; fi
exit 7
echo never
