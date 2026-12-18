/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "KmsGles.h"

#include <new>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <gbm.h>


#define TRACE(x...) fprintf(stderr, "kms gles: " x)

#ifndef GL_UNPACK_ROW_LENGTH_EXT
#	define GL_UNPACK_ROW_LENGTH_EXT 0x0CF2
#endif
#ifndef EGL_BUFFER_AGE_EXT
#	define EGL_BUFFER_AGE_EXT 0x313D
#endif
#ifndef GL_TEXTURE_EXTERNAL_OES
#	define GL_TEXTURE_EXTERNAL_OES 0x8D65
#endif

// DRM_FORMAT_XRGB8888 ('XR24'): B_RGB32's B, G, R, X in memory.
static const EGLint kFourccXrgb8888 = 0x34325258;

static PFNEGLCREATEIMAGEKHRPROC sCreateImage;
static PFNEGLDESTROYIMAGEKHRPROC sDestroyImage;
static PFNGLEGLIMAGETARGETTEXTURE2DOESPROC sImageTargetTexture;


struct KmsGlImport {
	EGLImageKHR			image;		// EGL_NO_IMAGE_KHR: uploaded
	GLuint				texture;
	bool				upload;
};


static const int32 kDamageHistory = 4;

// Debugging what the GPU pass shows (the frame buffer and the overlays):
// while this file exists, the next frame is read back into kDumpFile (a
// PPM) and the request removed. Looked for every 60 frames.
static const char* kDumpRequest = "/tmp/vos-kms-dump-request";
static const char* kDumpFile = "/tmp/vos-kms-frame.ppm";
static int32 sDumpCountdown = 0;


static void
dump_frame(uint32 width, uint32 height)
{
	std::vector<uint8> pixels((size_t)width * height * 4);
	glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, &pixels[0]);
	FILE* file = fopen(kDumpFile, "wb");
	if (file == NULL)
		return;
	fprintf(file, "P6\n%u %u\n255\n", width, height);
	// GL's rows go upwards
	for (int32 y = (int32)height - 1; y >= 0; y--) {
		const uint8* row = &pixels[(size_t)y * width * 4];
		for (uint32 x = 0; x < width; x++)
			fwrite(row + x * 4, 1, 3, file);
	}
	fclose(file);
}


struct KmsGlTarget {
	gbm_surface*		surface;
	EGLSurface			eglSurface;
	GLuint				texture;
	uint32				width;
	uint32				height;
	uint32				regionWidth;
	uint32				regionHeight;
	KmsRect				destination;
	// what each of the last frames changed, in surface pixels
	KmsRect				history[kDamageHistory];
	int32				frames;
};


static const char* kVertexShader =
	"attribute vec2 position;\n"
	"varying vec2 coordinate;\n"
	"void main() {\n"
	"	coordinate = vec2(position.x, 1.0 - position.y);\n"
	"	gl_Position = vec4(position * 2.0 - 1.0, 0.0, 1.0);\n"
	"}\n";

// B_RGB32 is B, G, R, X in memory: uploaded as RGBA, swizzled here
static const char* kFragmentShader =
	"precision mediump float;\n"
	"varying vec2 coordinate;\n"
	"uniform sampler2D source;\n"
	"void main() {\n"
	"	gl_FragColor = vec4(texture2D(source, coordinate).bgr, 1.0);\n"
	"}\n";


// An overlay: positions in region pixels scaled to 0..1, rows downwards,
// where the frame buffer quad's are upwards.
static const char* kOverlayVertexShader =
	"attribute vec2 position;\n"
	"attribute vec2 imagePosition;\n"
	"varying vec2 frameCoordinate;\n"
	"varying vec2 imageCoordinate;\n"
	"void main() {\n"
	"	frameCoordinate = position;\n"
	"	imageCoordinate = imagePosition;\n"
	"	gl_Position = vec4(position.x * 2.0 - 1.0, 1.0 - position.y * 2.0,\n"
	"		0.0, 1.0);\n"
	"}\n";

// Where the overlay is keyed, only over frame buffer pixels of the key
// colour: windows drawn over the view hide it.
static const char* kOverlayFragmentShader =
	"#extension GL_OES_EGL_image_external : require\n"
	"precision mediump float;\n"
	"varying vec2 frameCoordinate;\n"
	"varying vec2 imageCoordinate;\n"
	"uniform sampler2D frame;\n"
	"uniform samplerExternalOES image;\n"
	"uniform bool keyed;\n"
	"uniform vec3 key;\n"
	"void main() {\n"
	"	if (keyed) {\n"
	"		vec3 shown = floor(texture2D(frame, frameCoordinate).bgr * 255.0\n"
	"			+ 0.5);\n"
	"		if (any(greaterThan(abs(shown - key), vec3(0.5))))\n"
	"			discard;\n"
	"	}\n"
	"	gl_FragColor = vec4(texture2D(image, imageCoordinate).rgb, 1.0);\n"
	"}\n";

// The same over an overlay uploaded from its pixels: B, G, R, X in
// memory, uploaded as RGBA.
static const char* kUploadFragmentShader =
	"precision mediump float;\n"
	"varying vec2 frameCoordinate;\n"
	"varying vec2 imageCoordinate;\n"
	"uniform sampler2D frame;\n"
	"uniform sampler2D image;\n"
	"uniform bool keyed;\n"
	"uniform vec3 key;\n"
	"void main() {\n"
	"	if (keyed) {\n"
	"		vec3 shown = floor(texture2D(frame, frameCoordinate).bgr * 255.0\n"
	"			+ 0.5);\n"
	"		if (any(greaterThan(abs(shown - key), vec3(0.5))))\n"
	"			discard;\n"
	"	}\n"
	"	gl_FragColor = vec4(texture2D(image, imageCoordinate).bgr, 1.0);\n"
	"}\n";


static GLuint compile_shader(GLenum type, const char* text);


static GLuint
link_overlay_program(const char* fragmentText)
{
	GLuint vertex = compile_shader(GL_VERTEX_SHADER, kOverlayVertexShader);
	GLuint fragment = compile_shader(GL_FRAGMENT_SHADER, fragmentText);
	if (vertex == 0 || fragment == 0) {
		if (vertex != 0)
			glDeleteShader(vertex);
		if (fragment != 0)
			glDeleteShader(fragment);
		return 0;
	}
	GLuint program = glCreateProgram();
	glAttachShader(program, vertex);
	glAttachShader(program, fragment);
	glBindAttribLocation(program, 0, "position");
	glBindAttribLocation(program, 1, "imagePosition");
	glLinkProgram(program);
	glDeleteShader(vertex);
	glDeleteShader(fragment);
	GLint linked = 0;
	glGetProgramiv(program, GL_LINK_STATUS, &linked);
	if (!linked) {
		glDeleteProgram(program);
		return 0;
	}
	return program;
}


static GLuint
compile_shader(GLenum type, const char* text)
{
	GLuint shader = glCreateShader(type);
	glShaderSource(shader, 1, &text, NULL);
	glCompileShader(shader);
	GLint ok = 0;
	glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
	if (!ok) {
		char log[512] = {};
		glGetShaderInfoLog(shader, sizeof(log) - 1, NULL, log);
		TRACE("shader: %s\n", log);
		glDeleteShader(shader);
		return 0;
	}
	return shader;
}


static bool
has_extension(const char* list, const char* name)
{
	if (list == NULL)
		return false;
	size_t length = strlen(name);
	for (const char* found = strstr(list, name); found != NULL;
			found = strstr(found + 1, name)) {
		if ((found == list || found[-1] == ' ')
			&& (found[length] == ' ' || found[length] == '\0'))
			return true;
	}
	return false;
}


KmsGles::KmsGles()
	:
	fDisplay(NULL),
	fConfig(NULL),
	fContext(NULL),
	fDevice(NULL),
	fProgram(0),
	fPositionLocation(-1),
	fTextureLocation(-1),
	fUnpackSubimage(false),
	fBufferAge(false),
	fSoftware(false),
	fMaxTextureSize(0),
	fOverlayProgram(0),
	fOverlayPositionLocation(-1),
	fOverlayCoordinateLocation(-1),
	fOverlayFrameLocation(-1),
	fOverlayImageLocation(-1),
	fOverlayKeyedLocation(-1),
	fOverlayKeyLocation(-1),
	fUploadProgram(0),
	fUploadFrameLocation(-1),
	fUploadImageLocation(-1),
	fUploadKeyedLocation(-1),
	fUploadKeyLocation(-1),
	fImportFailed(false)
{
	fRenderer[0] = '\0';
}


KmsGles::~KmsGles()
{
	Uninit();
}


status_t
KmsGles::Init(gbm_device* device)
{
	PFNEGLGETPLATFORMDISPLAYEXTPROC getPlatformDisplay
		= (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress(
			"eglGetPlatformDisplayEXT");
	EGLDisplay display = getPlatformDisplay != NULL
		? getPlatformDisplay(EGL_PLATFORM_GBM_KHR, device, NULL)
		: eglGetDisplay((EGLNativeDisplayType)device);
	if (display == EGL_NO_DISPLAY)
		return B_NOT_SUPPORTED;
	EGLint major, minor;
	if (!eglInitialize(display, &major, &minor)) {
		TRACE("eglInitialize failed: 0x%x\n", eglGetError());
		return B_NOT_SUPPORTED;
	}
	if (!eglBindAPI(EGL_OPENGL_ES_API)) {
		eglTerminate(display);
		return B_NOT_SUPPORTED;
	}

	static const EGLint kAttributes[] = {
		EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
		EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8,
		EGL_ALPHA_SIZE, 0,
		EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
		EGL_NONE
	};
	EGLint count = 0;
	eglChooseConfig(display, kAttributes, NULL, 0, &count);
	EGLConfig* configs = count > 0
		? (EGLConfig*)malloc(sizeof(EGLConfig) * count) : NULL;
	EGLConfig chosen = NULL;
	if (configs != NULL
		&& eglChooseConfig(display, kAttributes, configs, count, &count)) {
		// the one the surfaces' format is
		for (EGLint i = 0; i < count && chosen == NULL; i++) {
			EGLint visual = 0;
			if (eglGetConfigAttrib(display, configs[i], EGL_NATIVE_VISUAL_ID,
					&visual) && (uint32)visual == GBM_FORMAT_XRGB8888)
				chosen = configs[i];
		}
	}
	free(configs);
	if (chosen == NULL) {
		TRACE("no XRGB8888 config\n");
		eglTerminate(display);
		return B_NOT_SUPPORTED;
	}

	static const EGLint kContext[] = {
		EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE
	};
	EGLContext context = eglCreateContext(display, chosen, EGL_NO_CONTEXT,
		kContext);
	if (context == EGL_NO_CONTEXT) {
		eglTerminate(display);
		return B_NOT_SUPPORTED;
	}
	const char* extensions = eglQueryString(display, EGL_EXTENSIONS);
	bool surfaceless = has_extension(extensions,
		"EGL_KHR_surfaceless_context");
	if (!surfaceless || !eglMakeCurrent(display, EGL_NO_SURFACE,
			EGL_NO_SURFACE, context)) {
		// the program is made with the first surface current
		surfaceless = false;
	}

	fDisplay = display;
	fConfig = chosen;
	fContext = context;
	fDevice = device;
	fBufferAge = has_extension(extensions, "EGL_EXT_buffer_age");
	if (surfaceless) {
		const char* renderer = (const char*)glGetString(GL_RENDERER);
		strlcpy(fRenderer, renderer != NULL ? renderer : "?",
			sizeof(fRenderer));
	}
	return B_OK;
}


void
KmsGles::Uninit()
{
	if (fDisplay == NULL)
		return;
	// the imports' textures went with the context
	for (std::map<uint64, KmsGlImport*>::iterator it = fImports.begin();
			it != fImports.end(); it++) {
		if (sDestroyImage != NULL && it->second->image != EGL_NO_IMAGE_KHR)
			sDestroyImage(fDisplay, it->second->image);
		delete it->second;
	}
	fImports.clear();
	fOverlayProgram = 0;
	fUploadProgram = 0;
	eglMakeCurrent(fDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
	if (fContext != NULL)
		eglDestroyContext(fDisplay, fContext);
	eglTerminate(fDisplay);
	fDisplay = NULL;
	fContext = NULL;
	fProgram = 0;
}


bool
KmsGles::_MakeCurrent(KmsGlTarget* target)
{
	if (!eglMakeCurrent(fDisplay, target->eglSurface, target->eglSurface,
			fContext))
		return false;
	if (fProgram != 0)
		return true;

	// the first time: the program and what the context can do
	const char* renderer = (const char*)glGetString(GL_RENDERER);
	strlcpy(fRenderer, renderer != NULL ? renderer : "?", sizeof(fRenderer));
	fSoftware = strstr(fRenderer, "llvmpipe") != NULL
		|| strstr(fRenderer, "softpipe") != NULL
		|| strstr(fRenderer, "Software") != NULL;
	const char* extensions = (const char*)glGetString(GL_EXTENSIONS);
	fUnpackSubimage = has_extension(extensions, "GL_EXT_unpack_subimage");
	GLint maxSize = 0;
	glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxSize);
	fMaxTextureSize = maxSize;

	GLuint vertex = compile_shader(GL_VERTEX_SHADER, kVertexShader);
	GLuint fragment = compile_shader(GL_FRAGMENT_SHADER, kFragmentShader);
	if (vertex == 0 || fragment == 0)
		return false;
	GLuint program = glCreateProgram();
	glAttachShader(program, vertex);
	glAttachShader(program, fragment);
	glBindAttribLocation(program, 0, "position");
	glLinkProgram(program);
	glDeleteShader(vertex);
	glDeleteShader(fragment);
	GLint linked = 0;
	glGetProgramiv(program, GL_LINK_STATUS, &linked);
	if (!linked) {
		glDeleteProgram(program);
		return false;
	}
	fProgram = program;
	fPositionLocation = 0;
	fTextureLocation = glGetUniformLocation(program, "source");
	bool overlays = _InitOverlays();
	TRACE("%s%s%s%s\n", fRenderer, fUnpackSubimage ? ", unpack subimage" : "",
		fBufferAge ? ", buffer age" : "", overlays ? ", overlays" : "");
	return true;
}


/*!	The overlay programs: one samples a dma-buf EGL imports (no copy),
	where the extensions are there; the other an overlay uploaded from its
	pixels, which every context can draw. Called with a surface current. */
bool
KmsGles::_InitOverlays()
{
	fUploadProgram = link_overlay_program(kUploadFragmentShader);
	if (fUploadProgram == 0)
		return false;
	fUploadFrameLocation = glGetUniformLocation(fUploadProgram, "frame");
	fUploadImageLocation = glGetUniformLocation(fUploadProgram, "image");
	fUploadKeyedLocation = glGetUniformLocation(fUploadProgram, "keyed");
	fUploadKeyLocation = glGetUniformLocation(fUploadProgram, "key");
	fOverlayPositionLocation = 0;
	fOverlayCoordinateLocation = 1;

	const char* eglExtensions = eglQueryString(fDisplay, EGL_EXTENSIONS);
	const char* glExtensions = (const char*)glGetString(GL_EXTENSIONS);
	if (!has_extension(eglExtensions, "EGL_EXT_image_dma_buf_import")
		|| !has_extension(eglExtensions, "EGL_KHR_image_base")
		|| !has_extension(glExtensions, "GL_OES_EGL_image_external"))
		return true;
	sCreateImage = (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress(
		"eglCreateImageKHR");
	sDestroyImage = (PFNEGLDESTROYIMAGEKHRPROC)eglGetProcAddress(
		"eglDestroyImageKHR");
	sImageTargetTexture = (PFNGLEGLIMAGETARGETTEXTURE2DOESPROC)
		eglGetProcAddress("glEGLImageTargetTexture2DOES");
	if (sCreateImage == NULL || sDestroyImage == NULL
		|| sImageTargetTexture == NULL)
		return true;
	GLuint program = link_overlay_program(kOverlayFragmentShader);
	if (program == 0)
		return true;
	fOverlayProgram = program;
	fOverlayFrameLocation = glGetUniformLocation(program, "frame");
	fOverlayImageLocation = glGetUniformLocation(program, "image");
	fOverlayKeyedLocation = glGetUniformLocation(program, "keyed");
	fOverlayKeyLocation = glGetUniformLocation(program, "key");
	return true;
}


void
KmsGles::ForgetOverlay(uint64 buffer, void (*released)(void*), void* cookie)
{
	std::lock_guard<std::mutex> lock(fForgottenLock);
	Forgotten forgotten = { buffer, released, cookie };
	fForgotten.push_back(forgotten);
}


void
KmsGles::DropForgotten(KmsGlTarget* target)
{
	{
		std::lock_guard<std::mutex> lock(fForgottenLock);
		if (fForgotten.empty())
			return;
	}
	if (!_MakeCurrent(target))
		return;
	_DropForgotten();
	eglMakeCurrent(fDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
}


//! Drops the imports of forgotten buffers. Called with a surface current.
void
KmsGles::_DropForgotten()
{
	std::vector<Forgotten> forgotten;
	{
		std::lock_guard<std::mutex> lock(fForgottenLock);
		forgotten.swap(fForgotten);
	}
	for (size_t i = 0; i < forgotten.size(); i++) {
		std::map<uint64, KmsGlImport*>::iterator found
			= fImports.find(forgotten[i].buffer);
		if (found == fImports.end())
			continue;
		glDeleteTextures(1, &found->second->texture);
		if (found->second->image != EGL_NO_IMAGE_KHR)
			sDestroyImage(fDisplay, found->second->image);
		delete found->second;
		fImports.erase(found);
	}
	// The frames that sampled them were submitted before this one; the
	// dma-buf's implicit fences keep a client's next drawing into one
	// behind those reads. Their owners may have them back.
	for (size_t i = 0; i < forgotten.size(); i++) {
		if (forgotten[i].released != NULL)
			forgotten[i].released(forgotten[i].cookie);
	}
}


/*!	The overlay's buffer as a texture: its dma-buf imported the first time,
	or, where the GPU cannot import it, a texture it is uploaded into. */
/*!	\a fourcc without its alpha: XRGB8888 for 0 (an area overlay) and
	ARGB8888, XBGR8888 for ABGR8888. */
/*static*/ uint32
KmsGles::_OpaqueFourcc(uint32 fourcc)
{
	switch (fourcc) {
		case kDrmFourccAbgr8888:
		case kDrmFourccXbgr8888:
			return kDrmFourccXbgr8888;
		default:
			return kDrmFourccXrgb8888;
	}
}


KmsGlImport*
KmsGles::_Import(const KmsOverlay& overlay)
{
	std::map<uint64, KmsGlImport*>::iterator found
		= fImports.find(overlay.buffer);
	if (found != fImports.end())
		return found->second;

	KmsGlImport* import = new(std::nothrow) KmsGlImport;
	if (import == NULL)
		return NULL;
	import->image = EGL_NO_IMAGE_KHR;
	import->texture = 0;
	import->upload = true;

	// A failed import of app_server's own memory (udmabuf) means the GPU
	// imports none: those are uploaded from then on. A client's dma-buf is
	// tried each time; one the GPU refuses is uploaded alone.
	bool foreign = overlay.fourcc != 0;
	if (fOverlayProgram != 0 && (foreign || !fImportFailed)) {
		const EGLint attributes[] = {
			EGL_WIDTH, (EGLint)overlay.width,
			EGL_HEIGHT, (EGLint)overlay.height,
			// alpha is not blended: the X formats sample it as opaque
			EGL_LINUX_DRM_FOURCC_EXT, (EGLint)_OpaqueFourcc(overlay.fourcc),
			EGL_DMA_BUF_PLANE0_FD_EXT, overlay.fd,
			EGL_DMA_BUF_PLANE0_OFFSET_EXT, (EGLint)overlay.offset,
			EGL_DMA_BUF_PLANE0_PITCH_EXT, (EGLint)overlay.stride,
			EGL_NONE
		};
		EGLImageKHR image = sCreateImage(fDisplay, EGL_NO_CONTEXT,
			EGL_LINUX_DMA_BUF_EXT, NULL, attributes);
		if (image != EGL_NO_IMAGE_KHR) {
			glGenTextures(1, &import->texture);
			glBindTexture(GL_TEXTURE_EXTERNAL_OES, import->texture);
			glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER,
				GL_LINEAR);
			glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER,
				GL_LINEAR);
			glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_S,
				GL_CLAMP_TO_EDGE);
			glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_T,
				GL_CLAMP_TO_EDGE);
			sImageTargetTexture(GL_TEXTURE_EXTERNAL_OES, (GLeglImageOES)image);
			if (glGetError() == GL_NO_ERROR) {
				import->image = image;
				import->upload = false;
				fImports[overlay.buffer] = import;
				return import;
			}
			glDeleteTextures(1, &import->texture);
			import->texture = 0;
			sDestroyImage(fDisplay, image);
		}
		EGLint error = eglGetError();
		if (foreign) {
			static int32 sReported = 0;
			if (sReported++ < 8) {
				fprintf(stderr, "kms gles: overlays: a client dma-buf was not "
					"imported (EGL 0x%x): fourcc 0x%08" B_PRIx32 ", %" B_PRIu32
					"x%" B_PRIu32 ", stride %" B_PRIu32 ", offset %" B_PRIu32
					"; it is uploaded\n", error, overlay.fourcc, overlay.width,
					overlay.height, overlay.stride, overlay.offset);
			}
		} else {
			// one GPU that cannot import one cannot import the others: the
			// next ones are uploaded from the start
			fImportFailed = true;
			TRACE("overlays: the GPU imports no dma-buf of memory (EGL 0x%x), "
				"they are uploaded\n", error);
		}
	}

	// the upload takes the frame buffer's byte order (XRGB8888) only
	uint32 opaque = _OpaqueFourcc(overlay.fourcc);
	if (opaque != (uint32)kFourccXrgb8888) {
		delete import;
		return NULL;
	}
	glGenTextures(1, &import->texture);
	glBindTexture(GL_TEXTURE_2D, import->texture);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, overlay.width, overlay.height, 0,
		GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	if (glGetError() != GL_NO_ERROR) {
		glDeleteTextures(1, &import->texture);
		delete import;
		return NULL;
	}
	fImports[overlay.buffer] = import;
	return import;
}


/*!	Draws the overlays over the frame buffer quad just drawn: the viewport
	is the region's destination, the scissor what is repainted. */
void
KmsGles::_DrawOverlays(KmsGlTarget* target,
	const std::vector<KmsOverlay>& overlays)
{
	if (fUploadProgram == 0 || overlays.empty())
		return;
	const float regionWidth = target->regionWidth;
	const float regionHeight = target->regionHeight;
	KmsRect regionBounds(0, 0, target->regionWidth, target->regionHeight);

	// the key is a colour exactly: no blending of neighbours
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, target->texture);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

	for (size_t i = 0; i < overlays.size(); i++) {
		const KmsOverlay& overlay = overlays[i];
		if (overlay.window.IsEmpty() || overlay.source.IsEmpty())
			continue;
		KmsRect shown = overlay.window.Intersect(regionBounds);
		if (shown.IsEmpty())
			continue;
		// imports bind on unit 1: unit 0 is the frame buffer's
		glActiveTexture(GL_TEXTURE1);
		KmsGlImport* import = _Import(overlay);
		if (import == NULL)
			continue;

		if (import->upload) {
			if (overlay.bits == NULL)
				continue;
			// the part shown, as the client left it
			glBindTexture(GL_TEXTURE_2D, import->texture);
			KmsRect part = overlay.source.Intersect(
				KmsRect(0, 0, overlay.width, overlay.height));
			_UploadRect(overlay.bits, overlay.stride, part);
			glUseProgram(fUploadProgram);
			glUniform1i(fUploadFrameLocation, 0);
			glUniform1i(fUploadImageLocation, 1);
			glUniform1i(fUploadKeyedLocation, overlay.keyed ? 1 : 0);
			glUniform3f(fUploadKeyLocation, overlay.key[0], overlay.key[1],
				overlay.key[2]);
		} else {
			glBindTexture(GL_TEXTURE_EXTERNAL_OES, import->texture);
			glUseProgram(fOverlayProgram);
			glUniform1i(fOverlayFrameLocation, 0);
			glUniform1i(fOverlayImageLocation, 1);
			glUniform1i(fOverlayKeyedLocation, overlay.keyed ? 1 : 0);
			glUniform3f(fOverlayKeyLocation, overlay.key[0], overlay.key[1],
				overlay.key[2]);
		}

		// the shown part's corners, in region and in buffer coordinates
		float left = shown.x / regionWidth;
		float right = shown.Right() / regionWidth;
		float top = shown.y / regionHeight;
		float bottom = shown.Bottom() / regionHeight;
		float scaleX = (float)overlay.source.width / overlay.window.width;
		float scaleY = (float)overlay.source.height / overlay.window.height;
		float imageLeft = (overlay.source.x
			+ (shown.x - overlay.window.x) * scaleX) / overlay.width;
		float imageRight = (overlay.source.x
			+ (shown.Right() - overlay.window.x) * scaleX) / overlay.width;
		float imageTop = (overlay.source.y
			+ (shown.y - overlay.window.y) * scaleY) / overlay.height;
		float imageBottom = (overlay.source.y
			+ (shown.Bottom() - overlay.window.y) * scaleY) / overlay.height;
		const GLfloat positions[] = {
			left, top, right, top, left, bottom, right, bottom
		};
		const GLfloat imagePositions[] = {
			imageLeft, imageTop, imageRight, imageTop,
			imageLeft, imageBottom, imageRight, imageBottom
		};
		glVertexAttribPointer(fOverlayPositionLocation, 2, GL_FLOAT, GL_FALSE,
			0, positions);
		glVertexAttribPointer(fOverlayCoordinateLocation, 2, GL_FLOAT,
			GL_FALSE, 0, imagePositions);
		glEnableVertexAttribArray(fOverlayPositionLocation);
		glEnableVertexAttribArray(fOverlayCoordinateLocation);
		glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
		glDisableVertexAttribArray(fOverlayPositionLocation);
		glDisableVertexAttribArray(fOverlayCoordinateLocation);
	}

	glActiveTexture(GL_TEXTURE1);
	glBindTexture(GL_TEXTURE_2D, 0);
	if (fOverlayProgram != 0)
		glBindTexture(GL_TEXTURE_EXTERNAL_OES, 0);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, target->texture);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
}


KmsGlTarget*
KmsGles::CreateTarget(uint32 width, uint32 height, uint32 regionWidth,
	uint32 regionHeight, const KmsRect& destination, status_t* _error)
{
	status_t error = B_NO_MEMORY;
	KmsGlTarget* target = NULL;
	if (fDisplay == NULL)
		error = B_NO_INIT;
	else if (fMaxTextureSize > 0 && ((int32)regionWidth > fMaxTextureSize
			|| (int32)regionHeight > fMaxTextureSize))
		error = B_BAD_VALUE;
	else
		target = new(std::nothrow) KmsGlTarget;
	if (target != NULL) {
		target->surface = NULL;
		target->eglSurface = EGL_NO_SURFACE;
		target->texture = 0;
		target->frames = 0;
		target->width = width;
		target->height = height;
		target->regionWidth = regionWidth;
		target->regionHeight = regionHeight;
		target->destination = destination;
		target->surface = gbm_surface_create(fDevice, width, height,
			GBM_FORMAT_XRGB8888, GBM_BO_USE_SCANOUT | GBM_BO_USE_RENDERING);
		if (target->surface != NULL) {
			target->eglSurface = eglCreateWindowSurface(fDisplay,
				(EGLConfig)fConfig, (EGLNativeWindowType)target->surface,
				NULL);
		}
		error = target->eglSurface != EGL_NO_SURFACE
			&& target->surface != NULL ? B_OK : B_NOT_SUPPORTED;
		if (error == B_OK && !_MakeCurrent(target))
			error = B_ERROR;
		if (error == B_OK && fMaxTextureSize > 0
			&& ((int32)regionWidth > fMaxTextureSize
				|| (int32)regionHeight > fMaxTextureSize))
			error = B_BAD_VALUE;
		if (error == B_OK) {
			glGenTextures(1, &target->texture);
			glBindTexture(GL_TEXTURE_2D, target->texture);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S,
				GL_CLAMP_TO_EDGE);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T,
				GL_CLAMP_TO_EDGE);
			glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, regionWidth, regionHeight,
				0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
			if (glGetError() != GL_NO_ERROR)
				error = B_NO_MEMORY;
		}
		if (error != B_OK) {
			TRACE("no %ux%u surface: %s (EGL 0x%x)\n", width, height,
				strerror(error), eglGetError());
			DestroyTarget(target);
			target = NULL;
		} else {
			eglMakeCurrent(fDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE,
				EGL_NO_CONTEXT);
		}
	}
	if (_error != NULL)
		*_error = error;
	return target;
}


void
KmsGles::DestroyTarget(KmsGlTarget* target)
{
	if (target == NULL)
		return;
	if (target->texture != 0 && _MakeCurrent(target))
		glDeleteTextures(1, &target->texture);
	eglMakeCurrent(fDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
	if (target->eglSurface != EGL_NO_SURFACE && target->eglSurface != NULL)
		eglDestroySurface(fDisplay, target->eglSurface);
	if (target->surface != NULL)
		gbm_surface_destroy(target->surface);
	delete target;
}


/*!	Uploads \a rect of \a source (4 bytes a pixel, rows \a bytesPerRow
	apart) into the texture bound to GL_TEXTURE_2D, at the same place. */
void
KmsGles::_UploadRect(const uint8* source, uint32 bytesPerRow,
	const KmsRect& rect)
{
	if (rect.IsEmpty())
		return;
	glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
	const uint8* first = source + (size_t)rect.y * bytesPerRow
		+ (size_t)rect.x * 4;
	if (fUnpackSubimage) {
		glPixelStorei(GL_UNPACK_ROW_LENGTH_EXT, bytesPerRow / 4);
		glTexSubImage2D(GL_TEXTURE_2D, 0, rect.x, rect.y, rect.width,
			rect.height, GL_RGBA, GL_UNSIGNED_BYTE, first);
		glPixelStorei(GL_UNPACK_ROW_LENGTH_EXT, 0);
		return;
	}
	size_t rowBytes = (size_t)rect.width * 4;
	fStaging.resize(rowBytes * rect.height);
	for (int32 y = 0; y < rect.height; y++) {
		memcpy(&fStaging[y * rowBytes], first + (size_t)y * bytesPerRow,
			rowBytes);
	}
	glTexSubImage2D(GL_TEXTURE_2D, 0, rect.x, rect.y, rect.width, rect.height,
		GL_RGBA, GL_UNSIGNED_BYTE, &fStaging[0]);
}


void
KmsGles::_Upload(KmsGlTarget* target, const uint8* source,
	uint32 sourceBytesPerRow, const KmsRect& rect)
{
	const uint8* first = source + (size_t)rect.y * sourceBytesPerRow
		+ (size_t)rect.x * 4;
	if (fUnpackSubimage) {
		glPixelStorei(GL_UNPACK_ROW_LENGTH_EXT, sourceBytesPerRow / 4);
		glTexSubImage2D(GL_TEXTURE_2D, 0, rect.x, rect.y, rect.width,
			rect.height, GL_RGBA, GL_UNSIGNED_BYTE, first);
		glPixelStorei(GL_UNPACK_ROW_LENGTH_EXT, 0);
		return;
	}
	// rows of the rectangle together first
	size_t rowBytes = (size_t)rect.width * 4;
	fStaging.resize(rowBytes * rect.height);
	for (int32 y = 0; y < rect.height; y++) {
		memcpy(&fStaging[y * rowBytes], first + (size_t)y * sourceBytesPerRow,
			rowBytes);
	}
	glTexSubImage2D(GL_TEXTURE_2D, 0, rect.x, rect.y, rect.width, rect.height,
		GL_RGBA, GL_UNSIGNED_BYTE, &fStaging[0]);
}


gbm_bo*
KmsGles::Render(KmsGlTarget* target, const uint8* source,
	uint32 sourceBytesPerRow, const std::vector<KmsRect>& damage, bool full,
	const std::vector<KmsOverlay>& overlays,
	const std::vector<KmsRect>& overlayDamage)
{
	if (!_MakeCurrent(target)) {
		TRACE("eglMakeCurrent: 0x%x\n", eglGetError());
		return NULL;
	}
	glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
	glBindTexture(GL_TEXTURE_2D, target->texture);
	KmsRect regionBounds(0, 0, target->regionWidth, target->regionHeight);
	KmsRect changed;
	if (source == NULL) {
		// nothing to show yet: black
		glDisable(GL_SCISSOR_TEST);
		glViewport(0, 0, target->width, target->height);
		glClearColor(0, 0, 0, 1);
		glClear(GL_COLOR_BUFFER_BIT);
		target->frames = 0;
		bool swapped = eglSwapBuffers(fDisplay, target->eglSurface);
		eglMakeCurrent(fDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE,
			EGL_NO_CONTEXT);
		return swapped ? gbm_surface_lock_front_buffer(target->surface)
			: NULL;
	}
	if (full) {
		_Upload(target, source, sourceBytesPerRow, regionBounds);
		changed = KmsRect(0, 0, target->width, target->height);
	} else {
		for (size_t i = 0; i < damage.size(); i++) {
			KmsRect rect = damage[i].Intersect(regionBounds);
			if (rect.IsEmpty())
				continue;
			_Upload(target, source, sourceBytesPerRow, rect);
			changed = changed.Union(kms_map_damage(rect, regionBounds,
				target->destination));
		}
	}
	// what an overlay's buffer changed: repainted from the frame buffer
	// texture as it is
	for (size_t i = 0; i < overlayDamage.size() && !full; i++) {
		KmsRect rect = overlayDamage[i].Intersect(regionBounds);
		if (!rect.IsEmpty()) {
			changed = changed.Union(kms_map_damage(rect, regionBounds,
				target->destination));
		}
	}

	// what this buffer misses: the frames since it was last shown
	EGLint age = 0;
	if (fBufferAge)
		eglQuerySurface(fDisplay, target->eglSurface, EGL_BUFFER_AGE_EXT, &age);
	KmsRect repaint = changed;
	bool whole = full || age <= 0 || age > target->frames
		|| age > kDamageHistory + 1;
	if (whole)
		repaint = KmsRect(0, 0, target->width, target->height);
	else {
		for (int32 i = 0; i < age - 1; i++)
			repaint = repaint.Union(target->history[i]);
	}
	for (int32 i = kDamageHistory - 1; i > 0; i--)
		target->history[i] = target->history[i - 1];
	target->history[0] = changed;
	target->frames++;

	glViewport(0, 0, target->width, target->height);
	if (whole) {
		glDisable(GL_SCISSOR_TEST);
		glClearColor(0, 0, 0, 1);
		glClear(GL_COLOR_BUFFER_BIT);
	}
	if (!repaint.IsEmpty()) {
		glEnable(GL_SCISSOR_TEST);
		// GL's rows go upwards
		glScissor(repaint.x, target->height - repaint.Bottom(), repaint.width,
			repaint.height);
		const KmsRect& d = target->destination;
		glViewport(d.x, target->height - d.Bottom(), d.width, d.height);
		static const GLfloat kQuad[] = { 0, 0, 1, 0, 0, 1, 1, 1 };
		glUseProgram(fProgram);
		glUniform1i(fTextureLocation, 0);
		glActiveTexture(GL_TEXTURE0);
		glVertexAttribPointer(fPositionLocation, 2, GL_FLOAT, GL_FALSE, 0,
			kQuad);
		glEnableVertexAttribArray(fPositionLocation);
		glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
		glDisableVertexAttribArray(fPositionLocation);
		_DrawOverlays(target, overlays);
		glDisable(GL_SCISSOR_TEST);
	}
	if (--sDumpCountdown <= 0) {
		sDumpCountdown = 60;
		struct stat request;
		if (stat(kDumpRequest, &request) == 0) {
			// with buffer age the buffer is whole after the repaint
			dump_frame(target->width, target->height);
			unlink(kDumpRequest);
			TRACE("frame read back into %s\n", kDumpFile);
		}
	}
	bool swapped = eglSwapBuffers(fDisplay, target->eglSurface);
	if (!swapped)
		TRACE("eglSwapBuffers: 0x%x\n", eglGetError());
	// not current anywhere: the next frame may come from another thread
	// (a mode set on app_server's, the present thread's frames)
	eglMakeCurrent(fDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
	return swapped ? gbm_surface_lock_front_buffer(target->surface) : NULL;
}


void
KmsGles::ReleaseFrame(KmsGlTarget* target, gbm_bo* bo)
{
	if (target != NULL && bo != NULL)
		gbm_surface_release_buffer(target->surface, bo);
}
