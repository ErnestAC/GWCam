#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
static long ms(void){struct timeval t;gettimeofday(&t,NULL);return t.tv_sec*1000L+t.tv_usec/1000;}
int main(void){
  int s=socket(AF_INET,SOCK_STREAM,0); struct sockaddr_in a; memset(&a,0,sizeof a);
  a.sin_family=AF_INET; a.sin_port=htons(8097); bind(s,(void*)&a,sizeof a); listen(s,4);
  printf("sizeof timeval=%d fd_set=%d\n",(int)sizeof(struct timeval),(int)sizeof(fd_set));
  for(int i=0;i<5;i++){ fd_set rf; FD_ZERO(&rf); FD_SET(s,&rf); struct timeval tv={0,100000};
    long t0=ms(); int r=select(s+1,&rf,NULL,NULL,&tv); printf("select r=%d errno=%d took %ld ms tv_after=%ld.%06ld\n",r,errno,ms()-t0,(long)tv.tv_sec,(long)tv.tv_usec); }
  long t0=ms(); usleep(100000); printf("usleep(100ms) took %ld ms\n", ms()-t0);
  return 0; }
