// SPDX-License-Identifier: BSD-3-Clause

#include "osmem.h"
#include <string.h>
#include <unistd.h>
#include <stdlib.h>
#include <stdio.h>
#include <sys/mman.h>
#include "block_meta.h"

#define ALIGN(size) (((size) + 7) & ~7)

// heap-ul threshold-ul si statusul heapului initializat cu FREE
struct block_meta *heap;
size_t threshold = 128 * 1024;
size_t heap_status = STATUS_FREE;

void *os_malloc(size_t size)
{
	// invalid malloc
	if (size <= 0)
		return NULL;
	// memoria pentru un bloc de memorie fara a lua in considerare si block_meta
	size_t memory_size = ALIGN(size);
	// verific daca memoria totala necesara este mai mare decat thresholdul pentru mmap
	if (memory_size + sizeof(struct block_meta) > threshold) {
		void *ptr = mmap(NULL, memory_size + sizeof(struct block_meta), 0x3, 0x22, -1, 0);

		if (ptr == (void *) -1)
			return NULL;
		struct block_meta *mem_block = (struct block_meta *)ptr;
		// creem blockul de memorie pentru memoria alocata cu mmap
		mem_block->size = memory_size;
		mem_block->status = STATUS_MAPPED;
		mem_block->next = NULL;
		mem_block->prev = NULL;
		// returnam pointerul de unde incepe memoria propriu-zis utilizabila
		return (void *)ptr + sizeof(struct block_meta);
	}
	// daca nu este destul de mare pentru thresholdul de mmap
	// daca heap-ul nu este initializat il prealocam cu 128 kb
	if (heap_status == STATUS_FREE) {
		void *memory = sbrk(128 * 1024);

		if (memory == (void *) -1)
			return NULL;
		heap = (struct block_meta *)memory;
		heap->size = 128 * 1024 - sizeof(struct block_meta);
		heap->status = STATUS_FREE;
		heap->next = NULL;
		heap->prev = NULL;
		heap_status = STATUS_ALLOC;
	}
	struct block_meta *aux = heap;
	struct block_meta *best_fit = NULL;
	// cautam cu algoritmul best_fit cel mai bun loc pentru a aloca memoria in heap
	while (aux) {
		if (aux->status == STATUS_FREE && aux->size >= memory_size) {
			if (!best_fit || aux->size < best_fit->size)
				best_fit = aux;
		}
		aux = aux->next;
	}
	// daca exista un loc bun de alocat il alocam acolo
	if (best_fit) {
		// dam split la blocul de memorie daca acestea poate fi impartit in doua blocuri valabile
		if (best_fit->size >= memory_size + sizeof(struct block_meta) + 8) {
			struct block_meta *new_block = (struct block_meta *)((char *)best_fit + memory_size + sizeof(struct block_meta));

			new_block->size = best_fit->size - memory_size - sizeof(struct block_meta);
			new_block->prev = best_fit;
			new_block->next = best_fit->next;
			new_block->status = STATUS_FREE;
			best_fit->next = new_block;
			best_fit->size = memory_size;
			if (new_block->next)
				new_block->next->prev = new_block;
		}
		// daca nu il putem impartii doar il alocam pe tot
		best_fit->status = STATUS_ALLOC;
		// returnam adresa de start
		return (char *)best_fit + sizeof(struct block_meta);
	}
	struct block_meta *last = heap;
	// daca nu am avut un loc ideal verificam daca putem sa extindem marimea ultimului bloc din heap
	while (last->next)
		last = last->next;
	// daca putem sa-l extindem il marim pentru marime
	if (last->status == STATUS_FREE) {
		void *extended_memory = sbrk(memory_size - last->size);

		if (extended_memory == (void *) -1)
			return NULL;
		last->size = memory_size;
		last->status = STATUS_ALLOC;
		return (char *)last + sizeof(struct block_meta);
	}
	// daca nu alocam un nou element in memorie pe care il adaugam la coada heapului
	void *new_memory = sbrk(memory_size + sizeof(struct block_meta));

	if (new_memory == (void *) -1)
		return NULL;
	struct block_meta *block = (struct block_meta *)new_memory;

	block->size = memory_size;
	block->status = STATUS_ALLOC;
	block->next = NULL;
	block->prev = last;
	last->next = block;
	return (char *)block + sizeof(struct block_meta);
}

void os_free(void *ptr)
{
	// cazul invalid
	if (ptr == NULL)
		return;
	// luam structura block_meta corespunzatoare ptr
	struct block_meta *block = (struct block_meta *)((char *)ptr - sizeof(struct block_meta));

	//daca este utilizat mmap atunci este eliberat cu munmap
	if (block->status == STATUS_MAPPED) {
		block->status = STATUS_FREE;
		munmap(block, block->size + sizeof(struct block_meta));
		return;
	}
	block->status = STATUS_FREE;
	struct block_meta *curr = heap;
	// daca nu eliberam memoria si dam coalesce la blocuri pentru a crea spatii libere maxime
	while (curr) {
		if (curr->status == STATUS_FREE) {
			struct block_meta *aux = curr;

			while (aux->next && aux->next->status == STATUS_FREE) {
				aux->size = aux->size + aux->next->size + sizeof(struct block_meta);
				aux->status = STATUS_FREE;
				aux->next = aux->next->next;
				if (aux->next)
					aux->next->prev = aux;
			}
		}
		curr = curr->next;
	}
}
void *os_calloc(size_t nmemb, size_t size)
{
	// cazuri invalide
	if (nmemb <= 0 || size <= 0)
		return NULL;
	size *= nmemb;
	// schimbam thresholdul mmap pentru calloc
	threshold = 4 * 1024;
	void *payload = os_malloc(size);

	// revenim la threshold normal
	threshold = 128 * 1024;
	// initializeaza in memorie cu 0
	memset(payload, 0, size);
	return payload;
}
void *os_realloc(void *ptr, size_t size)
{
	// cazuri speciale
	if (ptr == NULL)
		return os_malloc(size);
	if (size == 0) {
		os_free(ptr);
		return NULL;
	}
	// structura block_meta corespunzatoare ptr
	struct block_meta *block = (struct block_meta *)((char *)ptr - sizeof(struct block_meta));
	// memoria necesara pentru a aloca si sa fie aliniat
	size_t memory_size = ALIGN(size);
	// daca e deja liber
	if (block->status == STATUS_FREE)
		return NULL;
	// daca a fost folosit mmap
	if (block->status == STATUS_MAPPED) {
		void *memory = os_malloc(size);

		if (memory == NULL)
			return NULL;
		if (block->size >= memory_size)
			memcpy(memory, ptr, memory_size);
		else
			memcpy(memory, ptr, block->size);
		os_free(ptr);
		return memory;
	}
	struct block_meta *curr = heap;
	// coalesce la tot ca sa fim sigur ca avem spatii libere de dimensiune maxima
	while (curr) {
		if (curr->status == STATUS_FREE) {
			struct block_meta *aux = curr;

			while (aux->next && aux->next->status == STATUS_FREE) {
				aux->size = aux->size + aux->next->size + sizeof(struct block_meta);
				aux->status = STATUS_FREE;
				aux->next = aux->next->next;
				if (aux->next)
					aux->next->prev = aux;
			}
		}
		curr = curr->next;
	}
	// daca este posibil un split direct pentru ca marimea noua este mai mica
	if (block->size >= memory_size) {
		if (block->size >= memory_size + sizeof(struct block_meta) + 8) {
			struct block_meta *new_block = (struct block_meta *)((char *)block + memory_size + sizeof(struct block_meta));

			new_block->size = block->size - memory_size - sizeof(struct block_meta);
			new_block->status = STATUS_FREE;
			new_block->next = block->next;
			new_block->prev = block;
			block->next = new_block;
			block->size = memory_size;
			if (block->next)
				block->next->prev = block;
		}
		return ptr;
	}
	// daca este ultimul si poate fi extins
	if (!block->next) {
		void *extended_memory = sbrk(memory_size - block->size);

		if (extended_memory == (void *) -1)
			return NULL;
		block->size = memory_size;
		return ptr;
	}
	// daca nu este ultimul dar se poate realiza un coalesce pentru a avea destul spatiu
	if (block->next->status == STATUS_FREE && block->next->size + block->size + sizeof(struct block_meta) >= memory_size) {
		struct block_meta *aux = block;

		if (aux->next && aux->next->status == STATUS_FREE) {
			aux->size += aux->next->size + sizeof(struct block_meta);
			aux->next = aux->next->next;
			if (aux->next)
				aux->next->prev = aux;
		}
	}
	// dam split la noul bloc obtinut prin coalesce
	if (block->size >= memory_size) {
		if (block->size >= memory_size + sizeof(struct block_meta) + 8) {
			struct block_meta *new_block = (struct block_meta *)((char *)block + memory_size + sizeof(struct block_meta));

			new_block->size = block->size - memory_size - sizeof(struct block_meta);
			new_block->status = STATUS_FREE;
			new_block->next = block->next;
			new_block->prev = block;
			block->next = new_block;
			block->size = memory_size;
			if (block->next)
				block->next->prev = block;
		}
		return ptr;
	}
	// schimbam pozitia pointerului pentru ca nu poate fi scurtat sau prelungit in vreun fel si trebuie sa ii mutam adresa
	void *new_memory = os_malloc(size);

	if (new_memory == NULL)
		return NULL;
	memcpy(new_memory, ptr, block->size);
	os_free(ptr);
	return new_memory;
}
