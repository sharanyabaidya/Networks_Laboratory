all: smclient.c smserver.c
	gcc -Wall -o smserver smserver.c
	gcc -Wall -o smclient smclient.c
run_server: smserver
	./smserver 30064
run_client:smclient
	./smclient 127.0.0.1 30064
clean:
	rm -f smserver smclient 