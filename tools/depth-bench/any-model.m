/*
 * Latency bench for any one-image-in depth model, image or multiarray out,
 * including models with extra multiarray inputs (temporal caches).
 *
 *   clang -O2 -fobjc-arc tools/depth-bench/any-model.m -framework Foundation \
 *     -framework CoreML -framework CoreVideo -framework Accelerate -o any-model
 *   ./any-model Model.mlmodelc ane|gpu|all|cpu [runs]
 *
 * Prints: load ms, first prediction ms, then mean / median / p90 / max over
 * `runs` timed predictions after 5 warm ups. Each timed call includes the
 * input copy and the read back to float, like the plugin's worker.
 */
#import <Accelerate/Accelerate.h>
#import <CoreML/CoreML.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#include <stdlib.h>
#include <time.h>

static double now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}
static int cmp(const void *a, const void *b)
{
	double x = *(const double *)a, y = *(const double *)b;
	return (x > y) - (x < y);
}

int main(int argc, char **argv)
{
	@autoreleasepool {
		if (argc < 3)
			return 2;
		int runs = argc > 3 ? atoi(argv[3]) : 60;
		MLModelConfiguration *cfg = [MLModelConfiguration new];
		const char *u = argv[2];
		cfg.computeUnits = !strcmp(u, "ane")   ? MLComputeUnitsCPUAndNeuralEngine
				   : !strcmp(u, "gpu") ? MLComputeUnitsCPUAndGPU
				   : !strcmp(u, "cpu") ? MLComputeUnitsCPUOnly
						       : MLComputeUnitsAll;
		NSError *e = nil;
		double t0 = now_ms();
		MLModel *m = [MLModel modelWithContentsOfURL:[NSURL fileURLWithPath:@(argv[1])] configuration:cfg error:&e];
		double load = now_ms() - t0;
		if (!m) {
			printf("load failed: %s\n", e.localizedDescription.UTF8String);
			return 1;
		}
		MLFeatureDescription *in = nil, *out = nil;
		for (MLFeatureDescription *d in m.modelDescription.inputDescriptionsByName.allValues)
			if (d.type == MLFeatureTypeImage)
				in = d;
		out = m.modelDescription.outputDescriptionsByName[@"depth"];
		if (!out)
			out = m.modelDescription.outputDescriptionsByName.allValues.firstObject;
		size_t w = in.imageConstraint.pixelsWide, h = in.imageConstraint.pixelsHigh;
		CVPixelBufferRef pb;
		CVPixelBufferCreate(NULL, w, h, kCVPixelFormatType_32BGRA,
				    (__bridge CFDictionaryRef) @{(id)kCVPixelBufferIOSurfacePropertiesKey: @{}}, &pb);
		uint8_t *img = malloc(w * h * 4);
		for (size_t i = 0; i < w * h * 4; i++)
			img[i] = rand() & 0xff;
		float *dst = malloc(w * h * sizeof(float));
		/* Extra multiarray inputs (temporal caches): fp16 zeros, and each run
		 * copies the full cache in, as a host assembling the window would. */
		NSMutableDictionary *extra = [NSMutableDictionary new];
		NSMutableArray *srcs = [NSMutableArray new];
		size_t cache_bytes = 0;
		for (MLFeatureDescription *d in m.modelDescription.inputDescriptionsByName.allValues) {
			if (d.type != MLFeatureTypeMultiArray)
				continue;
			MLMultiArray *a = [[MLMultiArray alloc] initWithShape:d.multiArrayConstraint.shape
								    dataType:MLMultiArrayDataTypeFloat16
								       error:nil];
			extra[d.name] = a;
			[srcs addObject:[NSMutableData dataWithLength:a.count * 2]];
			cache_bytes += a.count * 2;
		}
		if (cache_bytes)
			printf("cache inputs %.1f MB\n", cache_bytes / 1e6);

		double (^once)(void) = ^double(void) {
			@autoreleasepool {
				double s = now_ms();
				CVPixelBufferLockBaseAddress(pb, 0);
				uint8_t *b = CVPixelBufferGetBaseAddress(pb);
				size_t st = CVPixelBufferGetBytesPerRow(pb);
				for (size_t y = 0; y < h; y++)
					memcpy(b + y * st, img + y * w * 4, w * 4);
				CVPixelBufferUnlockBaseAddress(pb, 0);
				NSError *err = nil;
				NSMutableDictionary *feed = [NSMutableDictionary new];
				feed[in.name] = [MLFeatureValue featureValueWithPixelBuffer:pb];
				__block NSUInteger k = 0;
				[extra enumerateKeysAndObjectsUsingBlock:^(NSString *key, MLMultiArray *a, BOOL *stop) {
					(void)stop;
					NSData *src = srcs[k++];
					[a getMutableBytesWithHandler:^(void *bytes, NSInteger size, NSArray *strides) {
						(void)strides;
						memcpy(bytes, src.bytes, (size_t)size < src.length ? (size_t)size : src.length);
					}];
					feed[key] = [MLFeatureValue featureValueWithMultiArray:a];
				}];
				MLDictionaryFeatureProvider *f = [[MLDictionaryFeatureProvider alloc]
					initWithDictionary:feed
						     error:&err];
				id<MLFeatureProvider> r = [m predictionFromFeatures:f error:&err];
				if (!r)
					return -1.0;
				MLFeatureValue *v = [r featureValueForName:out.name];
				if (v.type == MLFeatureTypeImage) {
					CVPixelBufferRef o = v.imageBufferValue;
					CVPixelBufferLockBaseAddress(o, kCVPixelBufferLock_ReadOnly);
					vImage_Buffer sv = {CVPixelBufferGetBaseAddress(o), CVPixelBufferGetHeight(o),
							    CVPixelBufferGetWidth(o), CVPixelBufferGetBytesPerRow(o)};
					vImage_Buffer dv = {dst, sv.height, sv.width, sv.width * 4};
					vImageConvert_Planar16FtoPlanarF(&sv, &dv, 0);
					CVPixelBufferUnlockBaseAddress(o, kCVPixelBufferLock_ReadOnly);
				} else {
					MLMultiArray *a = v.multiArrayValue;
					__block size_t n = a.count;
					[a getBytesWithHandler:^(const void *bytes, NSInteger size) {
						(void)size;
						if (a.dataType == MLMultiArrayDataTypeFloat16) {
							vImage_Buffer sv = {(void *)bytes, 1, n, n * 2};
							vImage_Buffer dv = {dst, 1, n, n * 4};
							vImageConvert_Planar16FtoPlanarF(&sv, &dv, 0);
						} else {
							memcpy(dst, bytes, n * 4 < w * h * 4 ? n * 4 : w * h * 4);
						}
					}];
				}
				return now_ms() - s;
			}
		};

		double first = once();
		for (int i = 0; i < 5; i++)
			once();
		double *t = malloc(sizeof(double) * runs), sum = 0;
		for (int i = 0; i < runs; i++) {
			t[i] = once();
			if (t[i] < 0) {
				printf("predict failed\n");
				return 1;
			}
			sum += t[i];
		}
		qsort(t, runs, sizeof(double), cmp);
		printf("%zux%zu %s load %.1f first %.1f mean %.2f median %.2f p90 %.2f max %.2f n %d\n", w, h, u,
		       load, first, sum / runs, t[runs / 2], t[runs * 9 / 10], t[runs - 1], runs);
		return 0;
	}
}
