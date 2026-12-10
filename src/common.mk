ifndef QCONFIG
QCONFIG=qconfig.mk
endif
include $(QCONFIG)

NAME = hailo8-qnx-pcie-driver
BUILDNAME = $(NAME)
LIBS+=pci
LIBS+=smmu
LIBS+=slog2

EXTRA_INCVPATH += $(PROJECT_ROOT)

EXTRA_SRCVPATH += $(PROJECT_ROOT)/pcie
EXTRA_SRCVPATH += $(PROJECT_ROOT)/fw
EXTRA_SRCVPATH += $(PROJECT_ROOT)/qnx

SRCS = main.c \
       ep_infra.c \
       ep_pcie.c \
       ep_vdma.c \
       ep_vdma_control.c \
       nnc.c \
       nnc_fw_ops.c \
       nnc_fw_valid.c \
       qnx_monitor.c \
       qnx_utils.c

USEFILE =
CCFLAGS += -fno-strict-aliasing

include $(MKFILES_ROOT)/qtargets.mk
