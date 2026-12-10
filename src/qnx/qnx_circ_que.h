#ifndef _HAILO_QNX_CIRC_BUF_H_
#define _HAILO_QNX_CIRC_BUF_H_

#define CIRC_CNT(head,tail,size) (((head) - (tail)) & ((size)-1))
#define CIRC_SPACE(head,tail,size) CIRC_CNT((tail),((head)+1),(size))

#endif /* _HAILO_QNX_CIRC_BUF_H_ */