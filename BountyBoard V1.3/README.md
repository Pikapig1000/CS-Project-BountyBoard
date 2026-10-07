#Build Run Sequence#
sudo apt update
sudo apt install -y build-essential cmake git libsqlite3-dev libssl-dev curl

rm -rf build

cmake -S . -B build

cmake --build build

./build/bounty_board_server

#Run on localhost:5000